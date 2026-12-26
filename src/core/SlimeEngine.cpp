// SlimeEngine.cpp - 核心计算引擎实现
//
// 设计要点：
//   * 扫描阶段：按行并行（OpenMP），行内分段（缓存覆盖段 / 计算段），
//     取消检查粒度约 65536 区块，进度按区块数 0.5% 步进上报。
//   * 严格匹配：行状态 64 位掩码比较；支持方向锁定与 90° 旋转变体。
//   * 密度搜索：行内窗口按行扫描 + popcount 统计（内存 O(W)，无整幅积分图）。
//   * 结果排序与参考实现（Python v2.9.1 + SlimeChecker.exe）一致：
//     按窗口中心距离升序，平局按光栅枚举序；提前停止使用“剩余集合距离下界”，
//     数学上保证仍返回全局最近 N 个。
#include "core/SlimeEngine.h"

#include <algorithm>
#include <queue>
#include <bit>
#include <intrin.h>   // v3.6.20：SLIME_PROFILE 用的 __rdtsc
#include <array>
#include <chrono>
#include <map>
#include <cmath>
#include <cstdlib>
#include <cctype>
#include <limits>
#include <condition_variable> // v3.4.13：归并线程 / 背压等待
#include <deque>                // v3.4.13：归并批次队列
#include <mutex>
#include <thread>
#include <tuple>
#include <unordered_set>
#include <unordered_map>
#include <sstream>
#include <iomanip>
#include <cstring>

#ifdef _OPENMP
#include <omp.h>
#endif

#include "core/CacheManager.h"
#include "core/FastMatch.h" // v3.3.0：AVX2 内核（运行时检测 + 标量回退）
#include "core/FastMt.h"
#include "core/FastJava.h"   // v3.6.16：Java 判定 AVX2    // v3.3.0（3.4）：AVX2 批量 MT19937（基岩版扫描）
#include "core/PerfLog.h"   // v3.3.7.2（任务书步骤 2 / P1-D）：引擎侧性能事件
#include "core/RandomGenerators.h"
#include "utils/IncidentLog.h" // v3.3.7.2：关键信息日志（性能事件与汇总写入同一文件）

namespace slime {

namespace {

// v3.6.16：Java 扫描是否走 AVX2 内核（运行期检测一次；SLIME_FASTJAVA=0 可强制标量对照）
// v3.6.20：SLIME_PROFILE=1 时的行内核计时（rdtsc 周期数）
// v3.7.1：GPU 回读的「每区块 1 字节」→ 64 位位图字。
//   标量写法每区块要一次移位+或（串行依赖），实测 0.97 ns/区块、占了 GPU 路径 60% 时间；
//   这里用 SSE2 的 movemask（x64 基线指令，无需 AVX2）一次出 16 位：0/1 字节比较后取每字节最高位。
inline uint64_t packBytesToBits(const uint8_t* src, int64_t n, int shiftBits) noexcept
{
#if defined(_M_X64) || defined(_M_IX86) || defined(__SSE2__)
    uint64_t acc = 0;
    int64_t i = 0;
    const __m128i one = _mm_set1_epi8(1);
    for (; i + 16 <= n; i += 16) {
        const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i));
        const int m = _mm_movemask_epi8(_mm_cmpeq_epi8(v, one));
        acc |= static_cast<uint64_t>(static_cast<uint16_t>(m)) << (shiftBits + i);
    }
    for (; i < n; ++i) {
        if (src[i]) acc |= 1ULL << (shiftBits + i);
    }
    return acc;
#else
    uint64_t acc = 0;
    for (int64_t i = 0; i < n; ++i) {
        if (src[i]) acc |= 1ULL << (shiftBits + i);
    }
    return acc;
#endif
}

// v3.7.1（用户要求）：GPU 占用率上限 —— 环境变量 SLIME_GPU_MAX_PCT（10~100），
//   由界面写进环境；引擎在每个瓦片后按占空比休眠，保持「GPU 忙时间 / 总时间」不超过上限。
// v3.15.4（次级开关审计）：改为**每次读取**（旧实现 static 缓存首次值 —— 用户运行中改
//   「GPU 占用率上限」后，后续搜索/后续瓦片仍用旧值，等于该开关不生效）。
int gpuLimitPercentEnv() noexcept
{
    const char* e = std::getenv("SLIME_GPU_MAX_PCT");
    int v = (e && *e) ? std::atoi(e) : 100;
    if (v < 10) v = 10;
    if (v > 100) v = 100;
    return v;
}

// v3.7.1：GPU 阶段两段计时（内核+回读 / 逐行集成），SLIME_PROFILE=1 时输出
std::atomic<int64_t> g_profGpuScanCycles{ 0 };
std::atomic<int64_t> g_profGpuIntegrateCycles{ 0 };
std::atomic<int64_t> g_profGpuChunks{ 0 };

const bool kScanProfileOn = []
{
    const char* e = std::getenv("SLIME_PROFILE");
    return e && *e == '1';
}();
std::atomic<int64_t> g_profKernelCycles{ 0 };
std::atomic<int64_t> g_profHits{ 0 };
std::atomic<int64_t> g_profPruned{ 0 };
std::atomic<int64_t> g_profKernelChunks{ 0 };

const bool kUseFastJava = []
{
    const char* e = std::getenv("SLIME_FASTJAVA");
    if (e && *e == '0') return false;
    return fastjava::available();
}();

// v3.6.20：扫描整字直路是否启用（SLIME_SCAN_FAST=0 可回退旧循环做 A/B）
const bool kUseScanFastPath = []
{
    const char* e = std::getenv("SLIME_SCAN_FAST");
    return !(e && *e == '0');
}();


// v3.3.7.2：原子取最大（多个工作线程可能并发上报内存峰值）
inline void atomicMaxDouble(std::atomic<double>& a, double v) noexcept
{
    double prev = a.load(std::memory_order_relaxed);
    while (v > prev && !a.compare_exchange_weak(prev, v, std::memory_order_relaxed)) {
    }
}

// ---------- 常量 ----------
// v3.1.1：不再限制总面积/总位图大小；超大区域自动切分为 z 分块（有界内存）。
// 经典单次路径：整区位图 ≤ kClassicWordsLimit words（约 512MB）
constexpr int64_t kClassicWordsLimit = 64'000'000LL;
// v3.4.11（用户拍板：集中常量 + 环境变量覆盖）：经典滑动路径的「提前停止判界分块行数」。
//   为什么是 64：滑动窗口一次 vertSum 初始化的开销按行摊薄（块越大越省），而判界粒度越细越早停；
//   64 行是两者的经验折中（不是 L3/缓存行推导值）。排障或做对照实验时可用
//   SLIME_STOP_BLOCK_ROWS=<n> 覆盖（1..4096）。单元测试用它验证「分块大小不影响结果」。
constexpr int64_t kStopBlockRowsDefault = 64;

// v3.9.4：智能范围的「行带高度」。带内连续升序（滑窗可用），带间按距离排序。
//   必须与并行/顺序滑窗的块大小一致，否则跨块行号跳变会算错。
//   可用 SLIME_SMART_BAND 覆盖（用于 A/B 测试）。
int64_t smartBandRows()
{
    static const int64_t v = []() -> int64_t {
        const char* e = std::getenv("SLIME_SMART_BAND");
        if (e == nullptr || *e == '\0') return 256;
        char* end = nullptr;
        const long long n = std::strtoll(e, &end, 10);
        if (end == e || n <= 0) return 256;
        return std::clamp<long long>(n, 8, 4096);
    }();
    return v;
}

int64_t stopBlockRows()
{
    static const int64_t v = []() -> int64_t {
        const char* e = std::getenv("SLIME_STOP_BLOCK_ROWS");
        if (e == nullptr || *e == '\0') return kStopBlockRowsDefault;
        char* end = nullptr;
        const long long n = std::strtoll(e, &end, 10);
        if (end == e || n <= 0) return kStopBlockRowsDefault;
        return std::clamp<long long>(n, 1, 4096);
    }();
    return v;
}

// 分块路径：单块位图 ≤ kChunkWordsLimit words（约 128MB）；并行使用全部用户线程
// （整图扫描目标 ≤ 50 分钟：12 线程 × 每线程 ~5 亿区块/秒 → ~60 亿区块/秒量级）
constexpr int64_t kChunkWordsLimit = 16'000'000LL;
constexpr int kChunkThreads = 12;
constexpr int64_t kScanStride = 65536;        // 扫描取消检查粒度
constexpr int32_t kBedrockBatch = 64;         // v3.3.0（3.4）：基岩版 AVX2 批量 MT19937 批大小
constexpr double kScanFrac0 = 0.0;            // 扫描进度区间 [0, 0.75)
constexpr double kScanFrac1 = 0.75;
constexpr double kMatchFrac0 = 0.75;          // 匹配进度区间 [0.75, 1.0)
constexpr double kMatchFrac1 = 1.0;

// Java 版单区块判定（任务书 6.1：精确 32 位溢出 + Java LCG）
// v3.1.0 优化：拆分为 行基座(rowBase，仅依赖 z 与种子，每行算一次)
//            + 每区块 x 相关项；二者在 uint64 域相加（加法交换律，mod 2^64 结果一致）。
inline int64_t mul64Wrap(int64_t a, int64_t b) noexcept
{
    return static_cast<int64_t>(static_cast<uint64_t>(a) * static_cast<uint64_t>(b));
}

// 每行常量：worldSeed + (int64)int32Mul(cz,cz)*4392871(64位回绕) + (int64)int32Mul(cz,389711)
inline uint64_t javaRowBase(int64_t worldSeed, int32_t cz) noexcept
{
    const int32_t t3i = int32Mul(cz, cz);
    const int32_t t4 = int32Mul(cz, 389711);
    uint64_t b = static_cast<uint64_t>(worldSeed);
    b += static_cast<uint64_t>(mul64Wrap(static_cast<int64_t>(t3i), 4392871LL));
    b += static_cast<uint64_t>(static_cast<int64_t>(t4));
    return b;
}

// 单个 x 项组合：se32(int32Mul(int32Mul(x,x),4987142)) + se32(int32Mul(x,5947611))
inline uint64_t javaXTail(int32_t x) noexcept
{
    const int32_t t1 = int32Mul(int32Mul(x, x), 4987142);
    const int32_t t2 = int32Mul(x, 5947611);
    uint64_t s = static_cast<uint64_t>(static_cast<int64_t>(t1));
    s += static_cast<uint64_t>(static_cast<int64_t>(t2));
    return s;
}

// 由行基座 + x 尾项判定（LCG 尾段与参考实现一致）
inline bool javaSlimeFromTail(uint64_t seed, uint64_t xTail) noexcept
{
    uint64_t s = seed + xTail;
    s ^= 987234911ULL;
    JavaRandom rng(s);
    return rng.nextInt(10) == 0;
}

inline bool isSlimeJavaFast(int64_t worldSeed, int32_t cx, int32_t cz) noexcept
{
    return javaSlimeFromTail(javaRowBase(worldSeed, cz), javaXTail(cx));
}

// 基岩版单区块判定（参考实现精确算法：MT19937，种子 = x*0x1F1F1F1F 低32位 ^ z）
// v3.1.0 优化：消除 twist 阶段全部取模（i+397 mod 624 == i-227 for i>=227），
// 分支用掩码代替，单函数内联完成 init(624) + twist(624) + 首次加扰输出。
inline uint32_t bedrockFirstDraw(uint32_t seed) noexcept
{
    uint32_t mt[624];
    mt[0] = seed;
    for (int i = 1; i < 624; ++i) {
        mt[i] = (1812433253UL * (mt[i - 1] ^ (mt[i - 1] >> 30)) + static_cast<uint32_t>(i)) & 0xFFFFFFFFUL;
    }
    // twist：y = (mt[i]&0x80000000)|(mt[i+1]&0x7FFFFFFF)
    //      mt[i] = mt[(i+397)%624] ^ (y>>1) ^ (y&1 ? 0x9908B0DF : 0)
    for (int i = 0; i < 227; ++i) {
        const uint32_t y = (mt[i] & 0x80000000UL) | (mt[i + 1] & 0x7FFFFFFFUL);
        mt[i] = mt[i + 397] ^ (y >> 1) ^ (0x9908B0DFUL & static_cast<uint32_t>(-static_cast<int32_t>(y & 1UL)));
    }
    for (int i = 227; i < 623; ++i) {
        const uint32_t y = (mt[i] & 0x80000000UL) | (mt[i + 1] & 0x7FFFFFFFUL);
        mt[i] = mt[i - 227] ^ (y >> 1) ^ (0x9908B0DFUL & static_cast<uint32_t>(-static_cast<int32_t>(y & 1UL)));
    }
    {
        const int i = 623;
        const uint32_t y = (mt[i] & 0x80000000UL) | (mt[0] & 0x7FFFFFFFUL);
        mt[i] = mt[396] ^ (y >> 1) ^ (0x9908B0DFUL & static_cast<uint32_t>(-static_cast<int32_t>(y & 1UL)));
    }
    uint32_t v = mt[0];
    v ^= (v >> 11);
    v ^= (v << 7) & 0x9D2C5680UL;
    v ^= (v << 15) & 0xEFC60000UL;
    v ^= (v >> 18);
    return v;
}

inline bool isSlimeBedrockFast(int32_t cx, int32_t cz) noexcept
{
    const uint32_t s = umul32Lo(static_cast<uint32_t>(cx), 0x1F1F1F1FUL) ^ static_cast<uint32_t>(cz);
    return (bedrockFirstDraw(s) % 10U) == 0U;
}

// v3.1.0：两区块并行判定。两条 MT 初始化链相互独立，融合进同一循环后
// 可被乱序执行核重叠（延迟隐藏），约提升 1.6~2 倍。
inline uint32_t bedrockChunkSeed(int32_t cx, uint32_t czu) noexcept
{
    return umul32Lo(static_cast<uint32_t>(cx), 0x1F1F1F1FUL) ^ czu;
}

inline void bedrockPairDraw(uint32_t seedA, uint32_t seedB, bool& slimeA, bool& slimeB) noexcept
{
    uint32_t mA[624];
    uint32_t mB[624];
    mA[0] = seedA;
    mB[0] = seedB;
    for (int i = 1; i < 624; ++i) {
        mA[i] = (1812433253UL * (mA[i - 1] ^ (mA[i - 1] >> 30)) + static_cast<uint32_t>(i)) & 0xFFFFFFFFUL;
        mB[i] = (1812433253UL * (mB[i - 1] ^ (mB[i - 1] >> 30)) + static_cast<uint32_t>(i)) & 0xFFFFFFFFUL;
    }
    for (int i = 0; i < 227; ++i) {
        const uint32_t yA = (mA[i] & 0x80000000UL) | (mA[i + 1] & 0x7FFFFFFFUL);
        const uint32_t yB = (mB[i] & 0x80000000UL) | (mB[i + 1] & 0x7FFFFFFFUL);
        mA[i] = mA[i + 397] ^ (yA >> 1) ^ (0x9908B0DFUL & static_cast<uint32_t>(-static_cast<int32_t>(yA & 1UL)));
        mB[i] = mB[i + 397] ^ (yB >> 1) ^ (0x9908B0DFUL & static_cast<uint32_t>(-static_cast<int32_t>(yB & 1UL)));
    }
    for (int i = 227; i < 623; ++i) {
        const uint32_t yA = (mA[i] & 0x80000000UL) | (mA[i + 1] & 0x7FFFFFFFUL);
        const uint32_t yB = (mB[i] & 0x80000000UL) | (mB[i + 1] & 0x7FFFFFFFUL);
        mA[i] = mA[i - 227] ^ (yA >> 1) ^ (0x9908B0DFUL & static_cast<uint32_t>(-static_cast<int32_t>(yA & 1UL)));
        mB[i] = mB[i - 227] ^ (yB >> 1) ^ (0x9908B0DFUL & static_cast<uint32_t>(-static_cast<int32_t>(yB & 1UL)));
    }
    {
        const uint32_t yA = (mA[623] & 0x80000000UL) | (mA[0] & 0x7FFFFFFFUL);
        const uint32_t yB = (mB[623] & 0x80000000UL) | (mB[0] & 0x7FFFFFFFUL);
        mA[623] = mA[396] ^ (yA >> 1) ^ (0x9908B0DFUL & static_cast<uint32_t>(-static_cast<int32_t>(yA & 1UL)));
        mB[623] = mB[396] ^ (yB >> 1) ^ (0x9908B0DFUL & static_cast<uint32_t>(-static_cast<int32_t>(yB & 1UL)));
    }
    uint32_t vA = mA[0], vB = mB[0];
    vA ^= (vA >> 11); vB ^= (vB >> 11);
    vA ^= (vA << 7) & 0x9D2C5680UL; vB ^= (vB << 7) & 0x9D2C5680UL;
    vA ^= (vA << 15) & 0xEFC60000UL; vB ^= (vB << 15) & 0xEFC60000UL;
    vA ^= (vA >> 18); vB ^= (vB >> 18);
    slimeA = (vA % 10U) == 0U;
    slimeB = (vB % 10U) == 0U;
}

// ---------- 区块位图（行主序，uint64 位压缩） ----------
class BitGrid {
public:
    bool init(int64_t x0, int64_t z0, int64_t w, int64_t h) noexcept
    {
        if (w <= 0 || h <= 0) return false;
        m_x0 = x0; m_z0 = z0; m_w = w; m_h = h;
        m_wpr = (w + 63) / 64;
        try {
            m_bits.assign(static_cast<size_t>(m_h * m_wpr), 0ULL);
        } catch (...) {
            return false;
        }
        return true;
    }
    int64_t wordsPerRow() const noexcept { return m_wpr; }
    int64_t wordCount() const noexcept { return m_h * m_wpr; }

    inline void setSlime(int64_t x, int64_t z) noexcept
    {
        const int64_t rx = x - m_x0;
        const int64_t rz = z - m_z0;
        m_bits[static_cast<size_t>(rz * m_wpr + (rx >> 6))] |= 1ULL << (rx & 63);
    }
    // 行位图起始指针（v3.1.0：整段寄存器累计后按字写入）
    inline uint64_t* rowBits(int64_t z) noexcept
    {
        return m_bits.data() + static_cast<size_t>((z - m_z0) * m_wpr);
    }
    inline const uint64_t* rowBits(int64_t z) const noexcept
    {
        return m_bits.data() + static_cast<size_t>((z - m_z0) * m_wpr);
    }
    inline bool isSlime(int64_t x, int64_t z) const noexcept
    {
        const int64_t rx = x - m_x0;
        const int64_t rz = z - m_z0;
        return (m_bits[static_cast<size_t>(rz * m_wpr + (rx >> 6))] >> (rx & 63)) & 1ULL;
    }
    // 行内 [x, x+len) 的 len 位（0 < len <= 64），低位对齐
    inline uint64_t segmentBits(int64_t z, int64_t x, int len) const noexcept
    {
        const int64_t rx = x - m_x0;
        const int64_t rz = z - m_z0;
        const uint64_t* row = m_bits.data() + static_cast<size_t>(rz * m_wpr);
        const int64_t word = rx >> 6;
        const int shift = static_cast<int>(rx & 63);
        uint64_t v;
        if (shift == 0) {
            v = row[word];
        } else {
            v = (row[word] >> shift);
            if (word + 1 < m_wpr) v |= (row[word + 1] << (64 - shift));
        }
        if (len < 64) v &= (1ULL << len) - 1ULL;
        return v;
    }
    // 行内 [x, x+len) 中置位个数（任意 len，分块 popcount）
    inline int countBits(int64_t z, int64_t x, int len) const noexcept
    {
        if (len <= 0) return 0;
        const int64_t rx = x - m_x0;
        const int64_t rz = z - m_z0;
        const uint64_t* row = m_bits.data() + static_cast<size_t>(rz * m_wpr);
        int64_t w0 = rx >> 6;
        const int shift0 = static_cast<int>(rx & 63);
        int cnt = 0;
        if (len <= 64) {
            uint64_t v = row[w0] >> shift0;
            if (shift0 != 0 && w0 + 1 < m_wpr) v |= row[w0 + 1] << (64 - shift0);
            if (len < 64) v &= (1ULL << len) - 1ULL;
            return popcount64(v);
        }
        // 首字
        if (shift0 != 0) {
            cnt += popcount64(row[w0] >> shift0);
            len -= 64 - shift0;
            ++w0;
        }
        // 中间整字
        while (len >= 64 && w0 < m_wpr) {
            cnt += popcount64(row[w0]);
            ++w0;
            len -= 64;
        }
        // 尾字
        if (len > 0 && w0 < m_wpr) {
            cnt += popcount64(row[w0] & ((1ULL << len) - 1ULL));
        }
        return cnt;
    }

    // v3.13.5：整幅位图快照/恢复（参数变化复用同一区域的判定结果）
    inline void copyWordsTo(std::vector<uint64_t>& out) const
    {
        out = m_bits;
    }
    inline bool copyWordsFrom(const std::vector<uint64_t>& in) noexcept
    {
        if (in.size() != m_bits.size()) return false;
        std::copy(in.begin(), in.end(), m_bits.begin());
        return true;
    }

private:
    static inline int popcount64(uint64_t v) noexcept
    {
#if defined(_MSC_VER) && defined(_M_X64)
        return static_cast<int>(__popcnt64(v));
#else
        return __builtin_popcountll(v);
#endif
    }

    int64_t m_x0 = 0, m_z0 = 0, m_w = 0, m_h = 0, m_wpr = 0;
    std::vector<uint64_t> m_bits;
};

// v3.13.5：同一区域/种子/版本的判定位图只保留一份。用户改图案、密度阈值或搜索
//   参数时，匹配阶段仍要重跑，但判定阶段可以跳过；这是纯内存缓存，不写磁盘。
struct BitmapReuseCache {
    std::mutex mu;
    bool valid = false;
    Version version = Version::Java;
    int64_t seed = 0;
    int64_t x0 = 0, z0 = 0, w = 0, h = 0;
    std::vector<uint64_t> words;
};

BitmapReuseCache& bitmapReuseCache()
{
    static BitmapReuseCache c;
    return c;
}

bool bitmapReuseEnabled() noexcept
{
    const char* e = std::getenv("SLIME_REUSE_BITMAP");
    return !(e && e[0] == '0' && e[1] == '\0');
}

constexpr int64_t kBitmapReuseMaxChunks = int64_t{ 64 } << 20; // 64M 区块 = 8MB 位图

// ---------- 进度发射器：200 步（0.5%）节流 ----------
// v3.10.3：GPU 阶段标记（livePhase=2 扫描中 / 3 匹配中；析构自动清零）——
//   供 GUI 在进度行明确显示「GPU 扫描/GPU 匹配」，GPU 干活时用户能看见。
struct GpuPhaseMark {
    std::atomic<int>* p = nullptr;
    int v = 0;
    GpuPhaseMark(std::atomic<int>* ptr, int value) : p(ptr), v(value)
    {
        if (p) p->store(v, std::memory_order_relaxed);
    }
    ~GpuPhaseMark()
    {
        if (p) p->store(0, std::memory_order_relaxed);
    }
};

class Emitter {
public:
    Emitter(const ProgressFn& cb, double f0, double f1, bool scanning,
            std::atomic<int64_t>* live = nullptr)
        : m_cb(cb), m_f0(f0), m_f1(f1), m_scanning(scanning), m_live(live)
    {
    }

    // done/total → fraction；多线程安全（CAS 抢占报点）
    void report(int64_t done, int64_t total, double speed, double eta) noexcept
    {
        // v3.3.7（任务书 P0-3）：累计「真实已扫描区块数」。
        // 该函数可能被 OpenMP 并行区的多个线程乱序调用，因此这里用 CAS 只累加
        // 「超过历史最大值」的增量（单调、无竞争、不会重复计数）。
        if (m_live) {
            int64_t prev = m_lastDone.load(std::memory_order_relaxed);
            while (done > prev) {
                if (m_lastDone.compare_exchange_weak(prev, done, std::memory_order_relaxed)) {
                    m_live->fetch_add(done - prev, std::memory_order_relaxed);
                    break;
                }
            }
        }
        if (!m_cb) return;
        const int step = (total > 0) ? static_cast<int>((done * 200) / total) : 200;
        int prev = m_lastStep.load(std::memory_order_relaxed);
        if (step > prev && m_lastStep.compare_exchange_strong(prev, step, std::memory_order_relaxed)) {
            const double span = m_f1 - m_f0;
            const double f = m_f0 + span * (static_cast<double>(done) / static_cast<double>(std::max<int64_t>(1, total)));
            m_cb(std::min(0.9999, f), m_scanning, speed, eta);
        }
    }
    void finish() noexcept
    {
        if (m_cb) m_cb(m_f1, m_scanning, 0.0, 0.0);
    }

private:
    const ProgressFn& m_cb;
    double m_f0, m_f1;
    bool m_scanning;
    std::atomic<int> m_lastStep{ -1 };
    std::atomic<int64_t>* m_live = nullptr; // v3.3.7：真实扫描计数（累计）
    std::atomic<int64_t> m_lastDone{ 0 };   // 本发射器已计入的历史最大值（单调）
};

// 点到矩形（轴对齐）最近距离
inline double distToRect(double x, double z, double x0, double x1, double z0, double z1) noexcept
{
    const double dx = std::max({ x0 - x, 0.0, x - x1 });
    const double dz = std::max({ z0 - z, 0.0, z - z1 });
    return std::sqrt(dx * dx + dz * dz);
}

// ---------- 匹配条目（含平局排序键） ----------
struct Scored {
    MatchResult m;
    double dist = 0.0;
    int64_t rank = 0;
    int64_t d2 = 0;   // v3.8.0：2×偏移的整数平方距离，用于「不可能进榜」的廉价剪枝
};

inline bool betterThan(const Scored& a, const Scored& b) noexcept
{
    if (a.dist != b.dist) return a.dist < b.dist;
    return a.rank < b.rank;
}

// 容量 N 的最大堆：始终保留“最好”的 N 个
// 以 betterThan 作为堆比较子时，堆顶 = 比较序最大者 = 当前最差者。
class TopNHeap {
public:
    explicit TopNHeap(int64_t cap) : m_cap(std::max<int64_t>(1, cap))
    {
        m_v.reserve(static_cast<size_t>(std::min<int64_t>(m_cap, 1 << 20)));
    }

    bool betterEq(const Scored& a, const Scored& b) const noexcept { return betterThan(a, b); }
    void push(const Scored& s)
    {
        auto cmp = [this](const Scored& a, const Scored& b) { return betterEq(a, b); };
        if (static_cast<int64_t>(m_v.size()) < m_cap) {
            m_v.push_back(s);
            std::push_heap(m_v.begin(), m_v.end(), cmp);
        } else if (betterEq(s, m_v.front())) {
            std::pop_heap(m_v.begin(), m_v.end(), cmp);
            m_v.back() = s;
            std::push_heap(m_v.begin(), m_v.end(), cmp);
        }
    }
    double worstDist() const noexcept
    {
        return m_v.empty() ? std::numeric_limits<double>::infinity() : m_v.front().dist;
    }
    // v3.8.0：当前最差者的整数平方距离（INT64_MAX = 还没满，无需剪枝）
    int64_t worstD2() const noexcept
    {
        return m_v.empty() ? std::numeric_limits<int64_t>::max() : m_v.front().d2;
    }
    bool full() const noexcept { return static_cast<int64_t>(m_v.size()) >= m_cap; }
    std::vector<Scored> sorted() const
    {
        std::vector<Scored> r = m_v;
        auto cmp = [this](const Scored& a, const Scored& b) { return betterEq(a, b); };
        std::sort(r.begin(), r.end(), cmp);
        return r;
    }

private:
    int64_t m_cap;
    std::vector<Scored> m_v;
};
// 图案旋转变体（含掩码预计算）
struct VariantMasks {
    int rows = 0, cols = 0;
    std::vector<uint64_t> enf; // 生效掩码（非灰格位）
    std::vector<uint64_t> grn; // 绿色期望位
    bool allIgnore = true;
};

inline VariantMasks makeVariant(const Pattern& p)
{
    VariantMasks v;
    v.rows = p.rows();
    v.cols = p.cols();
    v.enf.assign(static_cast<size_t>(v.rows), 0ULL);
    v.grn.assign(static_cast<size_t>(v.rows), 0ULL);
    for (int r = 0; r < v.rows; ++r) {
        uint64_t e = 0, g = 0;
        for (int c = 0; c < v.cols; ++c) {
            const CellState s = p.at(r, c);
            if (s != CellState::Ignore) {
                e |= 1ULL << c;
                if (s == CellState::Green) g |= 1ULL << c;
                v.allIgnore = false;
            }
        }
        v.enf[static_cast<size_t>(r)] = e;
        v.grn[static_cast<size_t>(r)] = g;
    }
    return v;
}

// ============================ v3.1.1 分块计划（整图搜索） ============================

// 图案/模式在各变体中的最大窗口行高（决定 z 分块重叠）
inline int64_t windowRowsMax(const SearchOptions& o) noexcept
{
    int64_t h = o.pattern.rows();
    if (!o.directionLocked) h = std::max<int64_t>(h, o.pattern.cols()); // 旋转后行数 = 列数
    return h;
}

// 按行数估算整区位图 words（h × ceil(w/64)），保证不溢出
inline int64_t gridWordsEstimate(int64_t w, int64_t h) noexcept
{
    return h * ((w + 63) / 64);
}

struct ChunkPlan {
    int64_t dataRowsCap = 0;  // 每块数据行数上限（含与上一块的 hMax-1 行重叠）
    int64_t anchorStep = 0;   // 每块新覆盖的锚点行数
    int64_t nChunks = 0;      // z 分块数量
    int64_t totalDataEvals = 0; // 全部块需扫描的数据行数（含重叠）
};

// 分块字容量（测试可用 SLIME_CHUNK_WORDS 缩小以便制造多分块）
inline int64_t chunkWordsCap() noexcept
{
    const char* v = std::getenv("SLIME_CHUNK_WORDS");
    if (v) {
        char* end = nullptr;
        const long long x = std::strtoll(v, &end, 10);
        // v3.3.8（任务 6 / E3）：下限从 1 MiB 放宽到 64 Ki words（512 KB 位图）——
        // E3-3 需要「2 MB/块」的位图（262144 words）做「位图变小对滑窗的收益」对照。
        if (end != v && x >= (1 << 16) && x <= kChunkWordsLimit) return static_cast<int64_t>(x);
    }
    return kChunkWordsLimit;
}

// v3.4.13（任务书第 3 步）：构建模式的**块数目标**。
//   * 只有「收集缓存条目」（构建模式）才启用；搜索/即停/旋转路径返回 1（几何不变）；
//   * 默认 = clamp(4×并发, 1, H/(2×hMax))：给每个线程至少 4 块（动态调度足够均衡），
//     同时用 H/(2×hMax) 收口，避免网格很大时重叠行（每块 hMax-1 行）反噬；
//   * 环境变量 SLIME_CHUNK_TARGET：=0 关闭（A/B 对照 / 回滚），=N 显式指定目标块数。
inline int64_t chunkTargetFor(bool collectCache, int conc, int64_t H, int64_t hMax) noexcept
{
    if (!collectCache) return 1;
    if (const char* v = std::getenv("SLIME_CHUNK_TARGET")) {
        if (*v) {
            const long long x = std::strtoll(v, nullptr, 10);
            return (x <= 0) ? 1 : static_cast<int64_t>(x);
        }
    }
    const int64_t maxUseful = std::max<int64_t>(1, H / std::max<int64_t>(1, 2 * hMax));
    return std::clamp<int64_t>(static_cast<int64_t>(std::max(1, conc)) * 4, 1, maxUseful);
}

// 与 runChunked 完全一致的分块几何（估算与执行共用同一常量）
inline ChunkPlan chunkPlanFor(int64_t H, int64_t wpr, int64_t hMax, int64_t capOverride = 0,
                               int64_t targetChunks = 1) noexcept
{
    ChunkPlan p;
    const int64_t cap = (capOverride > 0) ? capOverride : chunkWordsCap();
    const int64_t rowsFit = (hMax > 0) ? (cap / std::max<int64_t>(1, wpr)) : 0;
    p.dataRowsCap = std::clamp<int64_t>(rowsFit, hMax, H);
    // v3.4.13（任务书第 3 步）：**块数目标** —— 单块位图上限只当上限用是不够的：
    //   439.8 亿的构建场景里，段高 1028 行、单块能放 762 行 ⇒ 只切出 2 块，
    //   而并发是 12 ⇒ 10 个线程空闲（实测 CPU 17%）。这里在**构建模式**下按目标块数
    //   主动把块切小（重叠行代价由调用方的 H/(2*hMax) 收口）。
    //   搜索 / 即停 / 旋转路径不传该参数（默认 1）⇒ 几何完全不变。
    if (targetChunks > 1 && H > hMax) {
        const int64_t anchorRows = H - hMax + 1; // 需要覆盖的锚点行数
        const int64_t perChunkAnchors =
            std::max<int64_t>(1, (anchorRows + targetChunks - 1) / targetChunks);
        const int64_t rowsForTarget =
            std::clamp<int64_t>(perChunkAnchors + hMax - 1, hMax, H);
        if (rowsForTarget < p.dataRowsCap) p.dataRowsCap = rowsForTarget;
    }
    p.anchorStep = std::max<int64_t>(1, p.dataRowsCap - hMax + 1);
    int64_t start = 0;
    int64_t n = 0;
    int64_t evals = 0;
    while (start < H) {
        const int64_t rows = std::min(p.dataRowsCap, H - start);
        evals += rows;
        ++n;
        if (rows == p.dataRowsCap) {
            start += p.anchorStep;
        } else {
            start = H; // 末块
        }
    }
    p.nChunks = std::max<int64_t>(1, n);
    p.totalDataEvals = evals;
    return p;
}

// 变体窗口统计（与经典路径同一公式）
inline int64_t windowsTotalFor(const SearchOptions& o, int64_t W, int64_t H) noexcept
{
    int64_t total = 0;
    {
        const Pattern p0 = o.pattern;
        std::vector<Pattern> pats;
        pats.push_back(p0);
        if (!o.directionLocked) {
            Pattern q = p0;
            for (int i = 0; i < 3; ++i) {
                q = q.rotated();
                pats.push_back(q);
            }
        }
        for (const Pattern& p : pats) {
            const int64_t nAx = std::max<int64_t>(0, W - p.cols() + 1);
            const int64_t nAz = std::max<int64_t>(0, H - p.rows() + 1);
            total += nAx * nAz;
        }
    }
    return total;
}

// 全局并发数：分块路径 ≤ kChunkThreads 且 ≤ 用户请求线程数，并按**内存预算**再限一次。
// v3.3.7（任务书 P0-4）：单块位图 = dataRowsCap × wordsPerRow × 8 字节（默认约 128MB），
// 12 并发即约 1.5GB；这里用预算（默认 1.5GB，SLIME_CHUNK_BUDGET_MB 可覆盖）保证峰值可控。
inline int64_t chunkBudgetBytesEnv(int64_t userBudgetBytes = 0) noexcept
{
    // v3.3.9（任务书 2.1）：用户设置的内存上限优先（设置栏 → SearchOptions::memBudgetBytes）
    if (userBudgetBytes >= 64LL * 1024 * 1024) return userBudgetBytes;
    const char* v = std::getenv("SLIME_CHUNK_BUDGET_MB");
    if (v) {
        char* end = nullptr;
        const long long mb = std::strtoll(v, &end, 10);
        if (end != v && mb >= 64 && mb <= 65536) return static_cast<int64_t>(mb) * 1024 * 1024;
    }
    return 1536LL * 1024 * 1024; // 默认 1.5GB（验收 ≤4GB；实测 12 × 128MB = 1.5GB）
}

inline int chunkConcurrencyFor(int userThreads, int64_t perChunkBytes = 0,
                               int64_t userBudgetBytes = 0) noexcept
{
#ifdef _OPENMP
    int procs = omp_get_num_procs();
#else
    int procs = 1;
#endif
    const int base = std::max(1, std::min((userThreads <= 0) ? procs : userThreads, kChunkThreads));
    if (perChunkBytes <= 0) return base;
    const int64_t budget = chunkBudgetBytesEnv(userBudgetBytes);
    const int64_t byBudget = std::max<int64_t>(1, budget / perChunkBytes);
    return static_cast<int>(std::max<int64_t>(1, std::min<int64_t>(base, byBudget)));
}

inline bool forceChunkedEnv() noexcept
{
    const char* v = std::getenv("SLIME_FORCE_CHUNKED");
    return v && std::string(v) == "1";
}

// v3.3.7（P0-1）：跨块剪枝的 A/B 对照开关（SLIME_NO_PRUNE=1 关闭剪枝，仅用于测试/排障）
inline bool noPruneEnv() noexcept
{
    const char* v = std::getenv("SLIME_NO_PRUNE");
    return v && std::string(v) == "1";
}

// ============================ v3.2.0 GPU 扫描阶段 ============================
// 单瓦片字节预算（调参用环境变量 SLIME_GPU_TILE_BYTES）
inline int64_t gpuTileBytesEnv() noexcept
{
    const char* v = std::getenv("SLIME_GPU_TILE_BYTES");
    if (v) {
        char* end = nullptr;
        const long long x = std::strtoll(v, &end, 10);
        if (end != v && x >= (1 << 20) && x <= (1LL << 30)) return static_cast<int64_t>(x);
    }
    return 1LL << 28; // 默认 256MB/瓦片
}

// 图案 GPU 流式目前只验证过 AMD（gfx 系列）；NVIDIA/Intel 保留 CPU 正确性保护。
bool isAmdDevice(const GpuScan* gpu)
{
    if (!gpu) return false;
    std::string dn = gpu->deviceName();
    std::transform(dn.begin(), dn.end(), dn.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return dn.find("amd") != std::string::npos ||
           dn.find("advanced micro devices") != std::string::npos ||
           dn.find("gfx") != std::string::npos;
}

// GPU 判定扫描阶段（单线程驱动；由经典路径在 grid 分配后调用）。
// 网格位/缓存覆盖/新缓存收集/进度/取消的语义与 CPU 扫描路径完全一致：
//   - 行主序瓦片扫描（x 最快，瓦片 ≤ 预算字节）
//   - 缓存覆盖区间回读缓存（与 CPU 路径相同判定来源），其余由 GPU 字节置位
//   - 未缓存区间的新史莱姆坐标收集进 newChunks（仅 useCache+需收集时）
// 返回：1 = 完成；0 = GPU 不可用/失败（errOut 说明，调用方回退 CPU，残留位与
// CPU 结果逐位一致故无需清位图）；-1 = 取消。
// v3.7.2：GPU 瓦片描述（供双缓冲流水线使用）
struct GpuTile {
    int64_t xs, zA, tw, tz;
};

static int runGpuScanStage(const SearchOptions& opt,
                           const std::atomic<bool>& cancel,
                           Emitter& scanEm,
                           BitGrid& grid,
                           std::vector<std::pair<int, int>>& newChunks,
                           std::vector<uint8_t>& completedRows,
                           std::string& errOut) noexcept
{
    using clock = std::chrono::steady_clock;
    const auto t0 = clock::now();
    const auto elapsedMs = [&t0]() {
        return std::chrono::duration<double, std::milli>(clock::now() - t0).count();
    };

    const int64_t x0 = opt.minX, z0 = opt.minZ;
    const int64_t W = static_cast<int64_t>(opt.maxX) - opt.minX + 1;
    const int64_t H = static_cast<int64_t>(opt.maxZ) - opt.minZ + 1;
    const int64_t totalChunks = W * H;
    std::vector<int64_t> rowPixels(static_cast<size_t>(H), 0);
    completedRows.assign(static_cast<size_t>(H), 0);
    // v3.4.13：本函数读缓存的路径没有加锁语义（在 GPU 阶段里）⇒ 存在并发写者（构建模式）时
    //   改为不读缓存：collectNew 会退化成「整区未覆盖」⇒ 全量重算（结果正确，只是不用缓存捷径）。
    const bool useCache = (opt.version == Version::Bedrock) && opt.useCache &&
                          (opt.cache != nullptr) && (opt.cacheReadMu == nullptr);
    // v3.17.2: build mode must emit new cache entries from the GPU bitmap.
    // Build deliberately runs without cache reads (cacheReadMu != nullptr), so
    // tie collection to cacheWrite rather than to read-cache availability.
    const bool collectNew = opt.buildMode
                                ? (opt.cacheWrite != nullptr && !opt.cacheWriteDisabled)
                                : (useCache && !opt.cache->covers(opt.region()));

    // v3.12.1：缓存已经完整覆盖时不需要 GPU 重新判定；直接让经典 CPU 路径
    //   走「缓存位图填充」快路径（实测 4.19M 区块约 0.2 ms 扫描，而不是 GPU 重算）。
    if (useCache && !collectNew && opt.cache->covers(opt.region())) {
        // 2 = 本次不需要 GPU 重算（缓存完整覆盖），不是 GPU 失败。
        errOut.clear();
        return 2;
    }

    // v3.2.1：空指针/不可用显式保护——未注入或探测失败一律立即回退 CPU 路径
    // （GUI 默认关闭 GPU，仅在用户勾选且可用时注入；此处是最后一道防线）。
    if (!opt.gpuScan) {
        errOut = "GPU 未注入（gpuScan 为空）";
        return 0;
    }
    if (!opt.gpuScan->available()) {
        errOut = "GPU 不可用（available=false）";
        return 0;
    }
    if (W > (1LL << 31) || H > (1LL << 31)) { // 与 validate 一致，双保险
        errOut = "区域过大";
        return 0;
    }

    GpuPhaseMark gpuPhase(opt.livePhase, 2);   // v3.10.3：GUI 显示「GPU 扫描」
    scanEm.report(0, totalChunks, 0.0, 0.0);
    // 瓦片预算：Java 判定极快可大瓦片；基岩（~5600 万/秒）收紧到 32MB，
    // 保证瓦片粒度取消响应 <1s（验收项）。
    int64_t tileCap = gpuTileBytesEnv();
    if (opt.version == Version::Bedrock && tileCap > (1 << 25)) tileCap = 1 << 25;
    const int64_t zRowsBase = std::max<int64_t>(1, tileCap / std::max<int64_t>(1, W));

    std::vector<uint8_t> bytes;
    std::vector<std::pair<int64_t, int64_t>> cis;      // 候选缓存区间（行级，绝对坐标）
    std::vector<std::pair<int64_t, int64_t>> cRuns;    // 行内合并后的缓存段（绝对坐标）
    int64_t chunksDone = 0;

    // 行内 x 游走（相对行坐标 rx = x - x0；位图字索引/移位必须以相对坐标计算）：
    // compute 段按 64 对齐寄存器累计写回（与 CPU Java 路径同构），cached 段逐块回读缓存。
    const auto integrateRowPiece = [&](int64_t absZ, int64_t xA, int64_t xB, const uint8_t* brow) {
        cRuns.clear();
        if (useCache) {
            cis.clear();
            // v3.13.8: merger thread may rewrite ranges/bitmaps; snapshot under the cache lock.
            std::unique_lock<std::mutex> rangesLk;
            if (opt.cacheReadMu) rangesLk = std::unique_lock<std::mutex>(*opt.cacheReadMu);
            for (const Rect& rc : opt.cache->ranges()) {
                if (absZ >= rc.minZ && absZ <= rc.maxZ) {
                    const int64_t a = std::max<int64_t>(xA, static_cast<int64_t>(rc.minX));
                    const int64_t b = std::min<int64_t>(xB, static_cast<int64_t>(rc.maxX) + 1);
                    if (a < b) cis.emplace_back(a, b);
                }
            }
            if (!cis.empty()) {
                std::sort(cis.begin(), cis.end());
                int64_t cA = cis.front().first, cB = cis.front().second;
                for (size_t i = 1; i < cis.size(); ++i) {
                    if (cis[i].first <= cB) {
                        cB = std::max(cB, cis[i].second);
                    } else {
                        cRuns.emplace_back(cA, cB);
                        cA = cis[i].first;
                        cB = cis[i].second;
                    }
                }
                cRuns.emplace_back(cA, cB);
            }
        }
        const int64_t relA = xA - x0;   // 片起点（相对行）
        const int64_t relB = xB - x0;   // 片终点（相对行，含）
        uint64_t* rowW = grid.rowBits(absZ);
        const int czz = static_cast<int>(absZ);
        int64_t rx = relA;
        size_t ci = 0;
        while (rx < relB) {
            // compute 段（直到下一个缓存段起点，相对换算）
            const int64_t cStartRel = (ci < cRuns.size()) ? (cRuns[ci].first - x0) : INT64_MAX;
            const int64_t runEnd = std::min<int64_t>(relB, cStartRel);
            if (rx < runEnd) {
                while (rx < runEnd) {
                    const int64_t xe = std::min<int64_t>(runEnd, (rx & ~63LL) + 64);
                    // v3.7.1：整段一次算完（SSE2 movemask），避免逐区块移位/或的串行依赖
                    const uint64_t acc =
                        packBytesToBits(brow + (rx - relA), xe - rx, static_cast<int>(rx & 63));
                    rx = xe;
                    if (acc) rowW[(xe - 1) >> 6] |= acc;
                }
            }
            if (rx >= relB) break;
            // cached 段（绝对坐标逐块回读缓存；x 值域受 validate 限制，int 安全）
            const int cEndI = static_cast<int>(std::min<int64_t>(xB, cRuns[ci].second));
            for (int ax = static_cast<int>(std::max<int64_t>(xA, cRuns[ci].first)); ax < cEndI; ++ax) {
                if (opt.cache->isSlime(ax, czz)) grid.setSlime(static_cast<int64_t>(ax), absZ);
            }
            rx = static_cast<int64_t>(cEndI) - x0;
            ++ci;
        }
        // collectNew 第二遍（仅在需要时）：compute 段逐块检查字节
        const bool collectThisRow =
            collectNew && !(opt.buildMode && absZ >= opt.collectSkipZ0 && absZ <= opt.collectSkipZ1);
        if (collectThisRow) {
            rx = relA;
            ci = 0;
            while (rx < relB) {
                const int64_t cStartRel = (ci < cRuns.size()) ? (cRuns[ci].first - x0) : INT64_MAX;
                const int64_t runEnd = std::min<int64_t>(relB, cStartRel);
                for (; rx < runEnd; ++rx) {
                    if (brow[rx - relA]) newChunks.emplace_back(static_cast<int>(x0 + rx), czz);
                }
                if (rx >= relB) break;
                rx = std::min<int64_t>(relB, cRuns[ci].second - x0);
                ++ci;
            }
        }
    };

    // v3.7.2：双缓冲流水线 —— GPU 扫下一块的同时，CPU 集成当前块（此前是「扫完再集成」纯串行）。
    //   只在「不限制 GPU 占用率、且不是 profiling」时启用，避免与占空比休眠/计时逻辑互相干扰。
    std::vector<GpuTile> tiles;
    {
        int64_t pipeCapBytes = 16LL << 20;   // 每缓冲上限（默认 16MB，实测最优）
        if (const char* e = std::getenv("SLIME_GPU_PIPE_BYTES")) {
            const long long v = std::atoll(e);
            if (v > 0) pipeCapBytes = v;
        }
        const int64_t pipeCap = std::min<int64_t>(tileCap, pipeCapBytes);
        int64_t zA = 0;
        while (zA < H) {
            const int64_t tz = std::min<int64_t>(H - zA, zRowsBase);
            const int64_t twFull = std::max<int64_t>(1, pipeCap / std::max<int64_t>(1, tz));
            for (int64_t xs = 0; xs < W; xs += twFull) {
                const int64_t tw = std::min<int64_t>(W - xs, twFull);
                tiles.push_back(GpuTile{ xs, zA, tw, tz });
            }
            zA += tz;
        }
    }
    // v3.7.3：Java 版优先走「打包字」扫描（回读量 1/8，且集成退化为按字 OR）。
    //   仅当瓦片在行内按 64 对齐、且宽度是 64 的整数倍时可用；否则该瓦片回退字节路径。
    // v3.7.4：Java / 基岩都走打包字内核；但**缓存路径必须走字节路径**，
    //   因为逐行集成里包含「缓存覆盖段回读」与 collectNew 的记账，打包字快路径会绕过它们。
    // SLIME_GPU_NO_WORDS=1：诊断用，强制旧字节瓦片路径做 A/B（严格 GPU 模式忽略该开关）。
    // 严格模式下，字路径可用而调用失败时不再静默改走字节路径，而是直接报错。
    const char* noWordsEnv = std::getenv("SLIME_GPU_NO_WORDS");
    const bool noWordsForced = noWordsEnv && std::string(noWordsEnv) == "1";
    const bool wordsCapable = !useCache && !collectNew && !(noWordsForced && !opt.gpuRequired);
    // v3.16.x：不再要求瓦片 64 对齐；按起始偏移把字瓦片移位 OR 进位图。
    const auto integrateTileWords = [&](const GpuTile& t, const std::vector<uint64_t>& w) {
        const int64_t wpr = (t.tw + 63) / 64;
        const int64_t baseWord = t.xs >> 6;
        const int off = static_cast<int>(t.xs & 63);
        const uint64_t tailMask = (t.tw & 63) ? ((1ULL << (t.tw & 63)) - 1ULL) : ~0ULL;
        for (int64_t rz = 0; rz < t.tz; ++rz) {
            const uint64_t* src = w.data() + rz * wpr;
            uint64_t* dst = grid.rowBits(z0 + t.zA + rz) + baseWord;
            if (off == 0) {
                for (int64_t k = 0; k < wpr; ++k) {
                    uint64_t v = src[k];
                    if (k == wpr - 1) v &= tailMask;
                    dst[k] |= v;
                }
            } else {
                const int rshift = 64 - off;
                for (int64_t k = 0; k < wpr; ++k) {
                    uint64_t v = src[k];
                    if (k == wpr - 1) v &= tailMask;
                    dst[k] |= v << off;
                    if (baseWord + k + 1 < grid.wordsPerRow())
                        dst[k + 1] |= v >> rshift;
                }
            }
        }
    };

    const bool pipe = (gpuLimitPercentEnv() >= 100) && !kScanProfileOn && tiles.size() > 1;
    if (pipe) {
        std::vector<uint8_t> buf[2];
        std::vector<uint64_t> wbuf[2];
        bool usedWords[2] = { false, false };
        std::thread th;
        bool thActive = false;
        bool thOk = true;
        bool thUsedWords = false;
        std::string thErr;
        const auto runScan = [&](const GpuTile& t, std::vector<uint8_t>& b, std::vector<uint64_t>& w,
                                 bool& usedWords, std::string& err) -> bool {
            usedWords = false;
            if (wordsCapable) {
                const uint64_t wantWords =
                    static_cast<uint64_t>((t.tw + 63) / 64) * static_cast<uint64_t>(t.tz);
                std::string wErr;
                if (opt.gpuScan->scanRectWords(opt.version, opt.worldSeed, static_cast<int>(x0 + t.xs),
                                               static_cast<int>(z0 + t.zA), static_cast<int>(t.tw),
                                               static_cast<int>(t.tz), w, &wErr)) {
                    if (w.size() == wantWords) {
                        usedWords = true;
                        return true;
                    }
                    err = "GPU 字扫描输出长度不符（期望 " + std::to_string(wantWords) + " 字，实际 " +
                          std::to_string(w.size()) + " 字）";
                    if (opt.gpuRequired) return false;
                } else if (opt.gpuRequired) {
                    err = "GPU 字扫描失败（严格 GPU 模式不允许静默改用字节路径）：" +
                          (wErr.empty() ? std::string("未知错误") : wErr);
                    return false;
                }
            }
            const bool ok = opt.gpuScan->scanRect(
                opt.version, opt.worldSeed, static_cast<int>(x0 + t.xs), static_cast<int>(z0 + t.zA),
                static_cast<int>(t.tw), static_cast<int>(t.tz), b, &err);
            if (!ok) return false;
            if (opt.gpuRequired) {
                const uint64_t want = static_cast<uint64_t>(t.tw) * static_cast<uint64_t>(t.tz);
                if (b.size() != want) {
                    err = "GPU 字节扫描输出长度不符（期望 " + std::to_string(want) + " 字节，实际 " +
                          std::to_string(b.size()) + " 字节）";
                    return false;
                }
            }
            return true;
        };
        const auto integrateTile = [&](const GpuTile& t, const std::vector<uint8_t>& b,
                                       const std::vector<uint64_t>& w, bool usedWords) {
            if (usedWords) {
                integrateTileWords(t, w);
            } else {
                for (int64_t rz = 0; rz < t.tz; ++rz) {
                    integrateRowPiece(z0 + t.zA + rz, x0 + t.xs, x0 + t.xs + t.tw, b.data() + rz * t.tw);
                }
            }
            for (int64_t rz = 0; rz < t.tz; ++rz) {
                const int64_t row = t.zA + rz;
                rowPixels[static_cast<size_t>(row)] += t.tw;
                if (rowPixels[static_cast<size_t>(row)] >= W) completedRows[static_cast<size_t>(row)] = 1;
            }
            chunksDone += t.tw * t.tz;
            const double el = elapsedMs();
            const double speed = el > 0.0 ? (static_cast<double>(chunksDone) / el) * 1000.0 : 0.0;
            const double eta = speed > 1.0 ? (static_cast<double>(totalChunks - chunksDone) / speed) : 0.0;
            scanEm.report(chunksDone, totalChunks, speed, eta);
        };
        for (size_t i = 0; i < tiles.size(); ++i) {
            if (cancel.load(std::memory_order_relaxed)) {
                if (thActive) th.join();
                return -1;
            }
            const size_t cur = i & 1;
            if (i == 0) {
                if (!runScan(tiles[i], buf[cur], wbuf[cur], usedWords[cur], thErr)) {
                    errOut = thErr.empty() ? "GPU 扫描失败" : thErr;
                    return 0;
                }
            } else if (thActive) {
                th.join();
                thActive = false;
                usedWords[cur] = thUsedWords;
                if (!thOk) {
                    errOut = thErr.empty() ? "GPU 扫描失败" : thErr;
                    return 0;
                }
            }
            if (i + 1 < tiles.size()) {
                const size_t nxt = (i + 1) & 1;
                thOk = true;
                thErr.clear();
                th = std::thread([&, nxt]() {
                    thOk = runScan(tiles[i + 1], buf[nxt], wbuf[nxt], thUsedWords, thErr);
                });
                thActive = true;
            }
            integrateTile(tiles[i], buf[cur], wbuf[cur], usedWords[cur]);
        }
        if (thActive) th.join();
        return 1;
    }

    // 顺序路径（限制占用率 / profiling / 单瓦片时使用）
    std::vector<uint64_t> seqWords;
    for (const GpuTile& t : tiles) {
        if (cancel.load(std::memory_order_relaxed)) return -1;
        std::string err;
        const auto tScanStart = std::chrono::steady_clock::now();
        const unsigned long long tScan0 = kScanProfileOn ? __rdtsc() : 0ULL;
        bool usedWords = false;
        if (wordsCapable) {
            const uint64_t wantWords =
                static_cast<uint64_t>((t.tw + 63) / 64) * static_cast<uint64_t>(t.tz);
            std::string wErr;
            if (opt.gpuScan->scanRectWords(opt.version, opt.worldSeed, static_cast<int>(x0 + t.xs),
                                           static_cast<int>(z0 + t.zA), static_cast<int>(t.tw),
                                           static_cast<int>(t.tz), seqWords, &wErr)) {
                if (seqWords.size() == wantWords) {
                    usedWords = true;
                } else if (opt.gpuRequired) {
                    errOut = "GPU 字扫描输出长度不符（期望 " + std::to_string(wantWords) +
                             " 字，实际 " + std::to_string(seqWords.size()) + " 字）";
                    return 0;
                }
            } else if (opt.gpuRequired) {
                errOut = "GPU 字扫描失败（严格 GPU 模式不允许静默改用字节路径）：" +
                         (wErr.empty() ? std::string("未知错误") : wErr);
                return 0;
            }
        }
        if (!usedWords) {
            const bool ok = opt.gpuScan->scanRect(
                opt.version, opt.worldSeed, static_cast<int>(x0 + t.xs), static_cast<int>(z0 + t.zA),
                static_cast<int>(t.tw), static_cast<int>(t.tz), bytes, &err);
            if (!ok) {
                errOut = err.empty() ? "GPU 扫描失败" : err;
                return 0;
            }
            if (opt.gpuRequired) {
                const uint64_t want = static_cast<uint64_t>(t.tw) * static_cast<uint64_t>(t.tz);
                if (bytes.size() != want) {
                    errOut = "GPU 字节扫描输出长度不符（期望 " + std::to_string(want) +
                             " 字节，实际 " + std::to_string(bytes.size()) + " 字节）";
                    return 0;
                }
            }
        }
        const unsigned long long tScan1 = kScanProfileOn ? __rdtsc() : 0ULL;
        if (usedWords) {
            integrateTileWords(t, seqWords);
        } else {
            for (int64_t rz = 0; rz < t.tz; ++rz) {
                integrateRowPiece(z0 + t.zA + rz, x0 + t.xs, x0 + t.xs + t.tw, bytes.data() + rz * t.tw);
            }
        }
        // v3.7.1：按 GPU 占用率上限补一段休眠（上限 100% 时完全不睡）
        {
            const int pct = gpuLimitPercentEnv();
            if (pct < 100) {
                const auto tEnd = std::chrono::steady_clock::now();
                const double busyMs = std::chrono::duration<double, std::milli>(tEnd - tScanStart).count();
                const double idleMs = busyMs * (100.0 / pct - 1.0);
                if (idleMs > 0.2) {
                    std::this_thread::sleep_for(std::chrono::microseconds(
                        static_cast<long long>(idleMs * 1000.0)));
                }
            }
        }
        if (kScanProfileOn) {
            g_profGpuScanCycles.fetch_add(static_cast<int64_t>(tScan1 - tScan0), std::memory_order_relaxed);
            g_profGpuIntegrateCycles.fetch_add(static_cast<int64_t>(__rdtsc() - tScan1),
                                               std::memory_order_relaxed);
            g_profGpuChunks.fetch_add(t.tw * t.tz, std::memory_order_relaxed);
        }
        chunksDone += t.tw * t.tz;
        const double el = elapsedMs();
        const double speed = el > 0.0 ? (static_cast<double>(chunksDone) / el) * 1000.0 : 0.0;
        const double eta = speed > 1.0 ? (static_cast<double>(totalChunks - chunksDone) / speed) : 0.0;
        scanEm.report(chunksDone, totalChunks, speed, eta);
    }
    return 1;
}

// ==================== v3.19.0 严格 GPU 图案匹配 ====================
// 严格 GPU 模式（SearchOptions::gpuRequired）下不允许因环境开关 / 厂商 / 缓存 /
// 图案尺寸 / 命中上限等原因改用 CPU 匹配：
//   * ≤32×32 的图案直接调用 GPU pattern_stream（内核的行掩码是 uint32）；
//   * 更大的图案（validate 上限 64×64）按 ≤32 行 × ≤32 列切成子图案，各片在 GPU 上
//     匹配后由宿主按锚点求交 —— 宿主只做集合归并，不做任何图案判定；
//   * 命中超过单次回读上限时，单变体先尝试 countOnly + 局部窗口的精确恢复；
//     否则把锚点矩形二分后逐块 GPU 枚举并合并（仍全部在 GPU 上计算）。
// 任何 GPU 调用失败 / 返回越界结果都直接令本次搜索失败，不回退 CPU。
struct GpuPatternPiece {
    int rowOff = 0;
    int colOff = 0;
    int rows = 0;
    int cols = 0;
    std::vector<uint32_t> en;
    std::vector<uint32_t> gr;
};

static std::vector<GpuPatternPiece> buildGpuPatternPieces(const VariantMasks& vm)
{
    std::vector<GpuPatternPiece> pieces;
    for (int r0 = 0; r0 < vm.rows; r0 += 32) {
        const int rLen = (std::min)(32, vm.rows - r0);
        for (int c0 = 0; c0 < vm.cols; c0 += 32) {
            const int cLen = (std::min)(32, vm.cols - c0);
            const uint32_t colMask = (cLen >= 32) ? 0xFFFFFFFFu : ((1u << cLen) - 1u);
            GpuPatternPiece pc;
            pc.rowOff = r0;
            pc.colOff = c0;
            pc.rows = rLen;
            pc.cols = cLen;
            pc.en.resize(static_cast<size_t>(rLen));
            pc.gr.resize(static_cast<size_t>(rLen));
            bool any = false;
            for (int rr = 0; rr < rLen; ++rr) {
                const uint64_t e = vm.enf[static_cast<size_t>(r0 + rr)] >> c0;
                const uint64_t g = vm.grn[static_cast<size_t>(r0 + rr)] >> c0;
                pc.en[static_cast<size_t>(rr)] = static_cast<uint32_t>(e & colMask);
                pc.gr[static_cast<size_t>(rr)] = static_cast<uint32_t>(g & colMask);
                if (pc.en[static_cast<size_t>(rr)] != 0) any = true;
            }
            if (any) pieces.push_back(std::move(pc));
        }
    }
    return pieces;
}

// 严格 GPU 模式的前置条件：必须注入的是“可用的真实 GPU 提供者”。
// 自检（GpuScan::selfCheck）由调用方在注入前完成；这里再做一次轻量兜底，避免绕过
// gpuScanAttempted 直接把空/不可用提供者带入 CPU 扫描或匹配。
static bool strictGpuProviderReady(const SearchOptions& opt, std::string& err)
{
    if (!opt.gpuScan) {
        err = "严格 GPU 模式要求 GPU 后端，但未注入 GPU 提供者（gpuScan 为空）";
        return false;
    }
    if (!opt.gpuScan->available()) {
        err = "严格 GPU 模式要求 GPU 后端，但 GPU 提供者不可用（available=false）";
        return false;
    }
    if (!opt.gpuScan->isGpuDevice()) {
        err = "严格 GPU 模式要求真实物理 GPU，但当前提供者不是 GPU 设备（isGpuDevice=false）";
        return false;
    }
    return true;
}

// 严格 GPU 图案搜索：一次在 GPU 上完成史莱姆判定 + 图案匹配（不建 CPU 位图、不做 CPU 匹配）。
// 成功后补全 out（results/totalFound/stats/gpuMatchUsed）并返回；失败设置 out.error。
static void runStrictGpuPatternStage(const SearchOptions& opt,
                                     const std::atomic<bool>& cancel,
                                     const ProgressFn& progress,
                                     SearchOutcome& out)
{
    using clock = std::chrono::steady_clock;
    const auto t0 = clock::now();
    const auto elapsedMs = [&t0]() {
        return std::chrono::duration<double, std::milli>(clock::now() - t0).count();
    };

    const int64_t x0 = opt.minX, z0 = opt.minZ;
    const int64_t W = static_cast<int64_t>(opt.maxX) - x0 + 1;
    const int64_t H = static_cast<int64_t>(opt.maxZ) - z0 + 1;
    const int64_t totalChunks = W * H;

    // 变体构造顺序与 CPU 路径一致；完全相同的旋转变体去重（避免重复 GPU 计算）。
    std::vector<VariantMasks> variants;
    variants.push_back(makeVariant(opt.pattern));
    if (!opt.directionLocked) {
        Pattern rotated = opt.pattern;
        for (int i = 0; i < 3; ++i) {
            rotated = rotated.rotated();
            variants.push_back(makeVariant(rotated));
        }
    }
    {
        const auto sameVariant = [](const VariantMasks& a, const VariantMasks& b) {
            return a.rows == b.rows && a.cols == b.cols && a.allIgnore == b.allIgnore &&
                   a.enf == b.enf && a.grn == b.grn;
        };
        std::vector<VariantMasks> unique;
        unique.reserve(variants.size());
        for (const VariantMasks& vm : variants) {
            bool dup = false;
            for (const VariantMasks& u : unique) {
                if (sameVariant(vm, u)) {
                    dup = true;
                    break;
                }
            }
            if (!dup) unique.push_back(vm);
        }
        variants.swap(unique);
    }

    struct VariantPlan {
        const VariantMasks* vm = nullptr;
        std::vector<GpuPatternPiece> pieces;
        int64_t axMin = 0, axMax = -1, azMin = 0, azMax = -1;
        int64_t nAx = 0, nAz = 0;
        bool allIgnore = false;
    };
    std::vector<VariantPlan> plans;
    plans.reserve(variants.size());
    bool anyWindow = false;
    int64_t totalWindows = 0;
    for (const VariantMasks& vm : variants) {
        VariantPlan vp;
        vp.vm = &vm;
        vp.axMin = x0;
        vp.axMax = static_cast<int64_t>(opt.maxX) - vm.cols + 1;
        vp.azMin = z0;
        vp.azMax = static_cast<int64_t>(opt.maxZ) - vm.rows + 1;
        vp.nAx = (std::max)(int64_t{ 0 }, vp.axMax - vp.axMin + 1);
        vp.nAz = (std::max)(int64_t{ 0 }, vp.azMax - vp.azMin + 1);
        vp.allIgnore = vm.allIgnore;
        if (!vp.allIgnore) vp.pieces = buildGpuPatternPieces(vm);
        if (!vm.allIgnore && vp.pieces.empty()) vp.allIgnore = true; // 全部为 Ignore = 无约束
        if (!vp.allIgnore && vp.nAx > 0 && vp.nAz > 0) {
            anyWindow = true;
            totalWindows += vp.nAx * vp.nAz;
        }
        plans.push_back(std::move(vp));
    }

    // 没有任何可匹配的窗口（全灰图案 / 范围小于图案）：语义上的空结果。
    // 此时没有搜索计算可做，保持 gpuMatchUsed=false（不虚构 GPU 使用）。
    if (!anyWindow) {
        out.ok = true;
        out.totalFound = 0;
        out.stoppedEarly = false;
        out.stats.scannedChunks = totalChunks;
        out.stats.windowsEvaluated = 0;
        out.stats.scanMs = elapsedMs();
        out.stats.matchMs = out.stats.scanMs;
        out.stats.totalMs = out.stats.scanMs;
        out.stats.threadsUsed = opt.threads;
        if (opt.liveTotal) opt.liveTotal->store(totalChunks, std::memory_order_relaxed);
        if (opt.liveScanned) opt.liveScanned->fetch_add(totalChunks, std::memory_order_relaxed);
        if (progress) progress(kMatchFrac1, false, 0.0, 0.0);
        return;
    }

    const bool singleVariant = variants.size() == 1;
    int64_t cap = 4'000'000;
    if (opt.gpuHostBudgetBytes > 0) {
        cap = (std::max)(int64_t{ 256 }, (std::min)(cap, opt.gpuHostBudgetBytes / 32));
    }
    const uint32_t perCallCap = static_cast<uint32_t>((std::min)(cap, int64_t{ 4'000'000 }));
    // 自适应分块时单次调用的命中回读上限：更小的块便于把内存/回读控制在有界范围。
    const uint32_t tileCap = static_cast<uint32_t>((std::min)(cap, int64_t{ 1'000'000 }));

    TopNHeap heap(opt.targetCount);
    std::map<std::array<int, 4>, Scored> seenGpu;
    int64_t foundGpu = 0;
    int64_t variantBase = 0;

    const auto fail = [&](const std::string& msg) {
        out.ok = false;
        out.error = "GPU 图案匹配失败，已停止（严格 GPU 模式未回退 CPU）：" + msg;
        out.gpuFallbackReason = "GPU 图案匹配失败（未回退 CPU）：" + msg;
        out.stats.totalMs = elapsedMs();
        out.stats.matchMs = out.stats.totalMs;
    };
    const auto cancelHere = [&]() {
        out.cancelled = true;
        out.ok = false;
        out.stats.totalMs = elapsedMs();
    };

    const auto makeParams = [&](const GpuPatternPiece& pc, int64_t axMin, int64_t axMax,
                                int64_t azMin, int64_t azMax, uint32_t maxResults) {
        PatternMatchParams pp;
        pp.version = opt.version;
        pp.worldSeed = opt.worldSeed;
        pp.axMin = axMin + pc.colOff;
        pp.axMax = axMax + pc.colOff;
        pp.azMin = azMin + pc.rowOff;
        pp.azMax = azMax + pc.rowOff;
        pp.rows = pc.rows;
        pp.cols = pc.cols;
        pp.enableMasks = pc.en.data();
        pp.greenMasks = pc.gr.data();
        pp.maxResults = static_cast<int64_t>(maxResults);
        return pp;
    };

    const auto consumeAnchors = [&](const VariantPlan& vp, int64_t ax, int64_t az) {
        const int64_t cols = vp.vm->cols;
        const int64_t rows = vp.vm->rows;
        const int64_t off2x = 2 * ax + (cols - 1) - 2 * static_cast<int64_t>(opt.startX);
        const int64_t off2z = 2 * az + (rows - 1) - 2 * static_cast<int64_t>(opt.startZ);
        const int64_t d2 = off2x * off2x + off2z * off2z;
        const int64_t rank = variantBase + (ax - vp.axMin) * vp.nAz + (az - vp.azMin);
        const MatchResult m{ static_cast<int>(ax), static_cast<int>(ax + cols - 1),
                             static_cast<int>(az), static_cast<int>(az + rows - 1) };
        if (singleVariant) {
            ++foundGpu;
            if (heap.full() && d2 > heap.worstD2()) return;
            heap.push(Scored{ m, 0.5 * std::sqrt(static_cast<double>(d2)), rank, d2 });
        } else {
            const std::array<int, 4> key{ m.minX, m.maxX, m.minZ, m.maxZ };
            if (seenGpu.find(key) != seenGpu.end()) return;
            seenGpu.emplace(key, Scored{ m, 0.5 * std::sqrt(static_cast<double>(d2)), rank, d2 });
        }
    };

    // 单变体 / 单片的精确恢复：GPU countOnly 得全图命中数，再在起点附近用 GPU
    // 枚举局部窗口并按边界距离证明全局 top-N 已完整（与旧 GPU 图案路径同一算法）。
    const auto denseRecover = [&](const VariantPlan& vp, int64_t anchorCount,
                                  std::vector<MatchResult>& resultOut, uint32_t& totalHitsOut) -> bool {
        if (!singleVariant || vp.pieces.size() != 1) return false;
        const GpuPatternPiece& pc = vp.pieces[0];
        std::string denseErr;
        uint32_t totalHits = 0;
        PatternMatchParams cp = makeParams(pc, vp.axMin, vp.axMax, vp.azMin, vp.azMax, 1);
        cp.countOnly = true;
        cp.outTruncated = nullptr;
        cp.outTotalHits = &totalHits;
        std::vector<MatchResult> dummy;
        if (!opt.gpuScan->matchPattern(cp, cancel, dummy, &denseErr)) return false;
        if (totalHits == 0 || totalHits == 0xFFFFFFFFu) return false;
        const double density = static_cast<double>(totalHits) / static_cast<double>(anchorCount);
        if (!(density > 0.0)) return false;
        const double target = static_cast<double>((std::max)(int64_t{ 1 }, opt.targetCount));
        const double needArea = (std::max)(64.0, target * 8.0 / density);
        int64_t R = (std::max)(int64_t{ 32 },
                               static_cast<int64_t>(std::ceil(std::sqrt(needArea) * 0.5)) +
                                   (std::max)(vp.vm->cols, vp.vm->rows));
        const int64_t spanX = vp.axMax - vp.axMin + 1;
        const int64_t spanZ = vp.azMax - vp.azMin + 1;
        for (int iter = 0; iter < 10; ++iter) {
            if (cancel.load(std::memory_order_relaxed)) return false;
            const int64_t lx0 = (std::max)(vp.axMin, static_cast<int64_t>(opt.startX) - R);
            const int64_t lx1 = (std::min)(vp.axMax, static_cast<int64_t>(opt.startX) + R);
            const int64_t lz0 = (std::max)(vp.azMin, static_cast<int64_t>(opt.startZ) - R);
            const int64_t lz1 = (std::min)(vp.azMax, static_cast<int64_t>(opt.startZ) + R);
            if (lx0 > lx1 || lz0 > lz1) return false;
            const double expected = density * static_cast<double>(lx1 - lx0 + 1) *
                                    static_cast<double>(lz1 - lz0 + 1);
            if (expected > 2'000'000.0) {
                R /= 2;
                if (R < 8) return false;
                continue;
            }
            const int64_t capLocal = (std::max)(
                int64_t{ 4096 },
                (std::min)(int64_t{ 4'000'000 }, static_cast<int64_t>(expected * 8.0) + 1024));
            PatternMatchParams lp =
                makeParams(pc, lx0, lx1, lz0, lz1,
                           static_cast<uint32_t>((std::min)(capLocal, int64_t{ 4'000'000 })));
            bool localTruncated = false;
            lp.outTruncated = &localTruncated;
            std::vector<MatchResult> localRes;
            if (!opt.gpuScan->matchPattern(lp, cancel, localRes, &denseErr)) return false;
            if (localTruncated) return false;
            TopNHeap localHeap(opt.targetCount);
            for (const MatchResult& m : localRes) {
                // 子片锚点坐标 → 完整图案锚点坐标（≤32 切片时 colOff/rowOff 可能非零）。
                const int64_t ax = static_cast<int64_t>(m.minX) - pc.colOff;
                const int64_t az = static_cast<int64_t>(m.minZ) - pc.rowOff;
                if (ax < lx0 || ax > lx1 || az < lz0 || az > lz1 ||
                    m.maxX != m.minX + pc.cols - 1 || m.maxZ != m.minZ + pc.rows - 1) {
                    return false;
                }
                const int64_t off2x = 2 * ax + (vp.vm->cols - 1) -
                                      2 * static_cast<int64_t>(opt.startX);
                const int64_t off2z = 2 * az + (vp.vm->rows - 1) -
                                      2 * static_cast<int64_t>(opt.startZ);
                const int64_t d2 = off2x * off2x + off2z * off2z;
                if (localHeap.full() && d2 > localHeap.worstD2()) continue;
                const int64_t rank =
                    (ax - vp.axMin) * (vp.azMax - vp.azMin + 1) + (az - vp.azMin);
                const MatchResult full{ static_cast<int>(ax),
                                        static_cast<int>(ax + vp.vm->cols - 1),
                                        static_cast<int>(az),
                                        static_cast<int>(az + vp.vm->rows - 1) };
                localHeap.push(Scored{ full, 0.5 * std::sqrt(static_cast<double>(d2)), rank, d2 });
            }
            double boundary = std::numeric_limits<double>::infinity();
            const auto upd = [&](double v) {
                if (v < boundary) boundary = v;
            };
            upd(static_cast<double>(opt.startX) -
                ((static_cast<double>(lx0) - 1.0) + (vp.vm->cols - 1) * 0.5));
            upd(((static_cast<double>(lx1) + 1.0) + (vp.vm->cols - 1) * 0.5) -
                static_cast<double>(opt.startX));
            upd(static_cast<double>(opt.startZ) -
                ((static_cast<double>(lz0) - 1.0) + (vp.vm->rows - 1) * 0.5));
            upd(((static_cast<double>(lz1) + 1.0) + (vp.vm->rows - 1) * 0.5) -
                static_cast<double>(opt.startZ));
            boundary = (std::max)(0.0, boundary);
            if (localHeap.full() && localHeap.worstDist() < boundary - 1e-9) {
                resultOut.clear();
                for (const Scored& sc : localHeap.sorted()) resultOut.push_back(sc.m);
                totalHitsOut = totalHits;
                return true;
            }
            if (R >= (std::max)(spanX, spanZ)) return false;
            R *= 2;
        }
        return false;
    };

    for (const VariantPlan& vp : plans) {
        const int64_t variantArea = vp.nAx * vp.nAz;
        if (vp.allIgnore || variantArea <= 0) {
            // 与 CPU / 旧 GPU 路径一致：全灰变体不产生命中，但其锚点面积计入 rank 基数。
            if (vp.allIgnore) variantBase += variantArea;
            continue;
        }
        if (cancel.load(std::memory_order_relaxed)) {
            cancelHere();
            return;
        }

        // 单变体 + 单片：先整区一次调用；命中超限时先尝试精确恢复，再退回二分枚举。
        if (singleVariant && vp.pieces.size() == 1) {
            const GpuPatternPiece& pc = vp.pieces[0];
            PatternMatchParams pp =
                makeParams(pc, vp.axMin, vp.axMax, vp.azMin, vp.azMax, perCallCap);
            bool truncated = false;
            pp.outTruncated = &truncated;
            std::vector<MatchResult> res;
            std::string perr;
            if (!opt.gpuScan->matchPattern(pp, cancel, res, &perr)) {
                if (cancel.load(std::memory_order_relaxed)) {
                    cancelHere();
                    return;
                }
                fail("pattern_stream 调用失败（rows=" + std::to_string(pc.rows) +
                     ", cols=" + std::to_string(pc.cols) + "）：" +
                     (perr.empty() ? std::string("未知错误") : perr));
                return;
            }
            if (!truncated) {
                for (const MatchResult& m : res) {
                    if (m.minX < pp.axMin || m.minX > pp.axMax || m.minZ < pp.azMin ||
                        m.minZ > pp.azMax || m.maxX != m.minX + pc.cols - 1 ||
                        m.maxZ != m.minZ + pc.rows - 1) {
                        fail("pattern_stream 返回了越界/形状非法的命中");
                        return;
                    }
                    consumeAnchors(vp, m.minX - pc.colOff, m.minZ - pc.rowOff);
                }
                variantBase += variantArea;
                continue;
            }
            std::vector<MatchResult> denseResults;
            uint32_t denseTotal = 0;
            if (denseRecover(vp, variantArea, denseResults, denseTotal)) {
                for (const MatchResult& m : denseResults) {
                    if (m.minX < vp.axMin || m.minX > vp.axMax || m.minZ < vp.azMin ||
                        m.minZ > vp.azMax || m.maxX != m.minX + vp.vm->cols - 1 ||
                        m.maxZ != m.minZ + vp.vm->rows - 1) {
                        fail("GPU 图案精确恢复返回了越界/形状非法的命中");
                        return;
                    }
                    consumeAnchors(vp, m.minX, m.minZ);
                }
                foundGpu = static_cast<int64_t>(denseTotal);
                variantBase += variantArea;
                continue;
            }
        }

        // 通用路径：按锚点矩形二分（命中超过 tileCap 就继续切），逐块 GPU 匹配。
        // 多片变体：同一 tile 的各片命中在宿主侧按锚点坐标求交；单片时直接消费。
        struct Tile {
            int64_t ax0, ax1, az0, az1;
        };
        std::vector<Tile> stack;
        stack.push_back(Tile{ vp.axMin, vp.axMax, vp.azMin, vp.azMax });
        while (!stack.empty()) {
            if (cancel.load(std::memory_order_relaxed)) {
                cancelHere();
                return;
            }
            const Tile t = stack.back();
            stack.pop_back();
            if (t.ax0 > t.ax1 || t.az0 > t.az1) continue;
            bool truncated = false;
            std::vector<std::vector<std::pair<int32_t, int32_t>>> lists;
            lists.reserve(vp.pieces.size());
            for (const GpuPatternPiece& pc : vp.pieces) {
                PatternMatchParams pp =
                    makeParams(pc, t.ax0, t.ax1, t.az0, t.az1, tileCap);
                bool pTrunc = false;
                pp.outTruncated = &pTrunc;
                std::vector<MatchResult> res;
                std::string perr;
                if (!opt.gpuScan->matchPattern(pp, cancel, res, &perr)) {
                    if (cancel.load(std::memory_order_relaxed)) {
                        cancelHere();
                        return;
                    }
                    fail("pattern_stream 调用失败（rows=" + std::to_string(pc.rows) +
                         ", cols=" + std::to_string(pc.cols) + "）：" +
                         (perr.empty() ? std::string("未知错误") : perr));
                    return;
                }
                if (pTrunc) {
                    truncated = true;
                    break;
                }
                std::vector<std::pair<int32_t, int32_t>> anchors;
                anchors.reserve(res.size());
                for (const MatchResult& m : res) {
                    if (m.minX < pp.axMin || m.minX > pp.axMax || m.minZ < pp.azMin ||
                        m.minZ > pp.azMax || m.maxX != m.minX + pc.cols - 1 ||
                        m.maxZ != m.minZ + pc.rows - 1) {
                        fail("pattern_stream 返回了越界/形状非法的命中");
                        return;
                    }
                    anchors.emplace_back(static_cast<int32_t>(m.minX - pc.colOff),
                                         static_cast<int32_t>(m.minZ - pc.rowOff));
                }
                lists.push_back(std::move(anchors));
            }
            if (truncated) {
                if (t.ax0 == t.ax1 && t.az0 == t.az1) {
                    fail("单个锚点的命中数超过单次回读上限，无法继续二分");
                    return;
                }
                if ((t.ax1 - t.ax0) >= (t.az1 - t.az0)) {
                    const int64_t mid = t.ax0 + (t.ax1 - t.ax0) / 2;
                    stack.push_back(Tile{ mid + 1, t.ax1, t.az0, t.az1 });
                    stack.push_back(Tile{ t.ax0, mid, t.az0, t.az1 });
                } else {
                    const int64_t mid = t.az0 + (t.az1 - t.az0) / 2;
                    stack.push_back(Tile{ t.ax0, t.ax1, mid + 1, t.az1 });
                    stack.push_back(Tile{ t.ax0, t.ax1, t.az0, mid });
                }
                continue;
            }
            if (vp.pieces.size() == 1) {
                for (const auto& a : lists[0]) consumeAnchors(vp, a.first, a.second);
            } else {
                std::vector<std::pair<int32_t, int32_t>> inter = std::move(lists[0]);
                const auto anchorKey = [](int32_t ax, int32_t az) {
                    return (static_cast<uint64_t>(static_cast<uint32_t>(ax)) << 32) |
                           static_cast<uint32_t>(az);
                };
                for (size_t pi = 1; pi < lists.size() && !inter.empty(); ++pi) {
                    std::unordered_set<uint64_t> have;
                    have.reserve(lists[pi].size() * 2 + 1);
                    for (const auto& a : lists[pi]) have.insert(anchorKey(a.first, a.second));
                    inter.erase(std::remove_if(inter.begin(), inter.end(),
                                               [&](const auto& a) {
                                                   return have.find(anchorKey(a.first, a.second)) ==
                                                          have.end();
                                               }),
                                inter.end());
                }
                for (const auto& a : inter) consumeAnchors(vp, a.first, a.second);
            }
        }
        variantBase += variantArea;
    }

    if (!singleVariant) {
        for (const auto& kv : seenGpu) {
            ++foundGpu;
            if (heap.full() && kv.second.d2 > heap.worstD2()) continue;
            heap.push(kv.second);
        }
    }
    if (cancel.load(std::memory_order_relaxed)) {
        cancelHere();
        return;
    }

    const std::vector<Scored> sorted = heap.sorted();
    out.results.clear();
    out.results.reserve(sorted.size());
    for (const Scored& s : sorted) out.results.push_back(s.m);
    out.totalFound = foundGpu;
    out.stoppedEarly = false;
    out.truncated = false;
    out.gpuMatchUsed = true;
    out.gpuScanUsed = false;
    out.stats.scannedChunks = totalChunks;
    out.stats.windowsEvaluated = totalWindows;
    out.stats.scanMs = elapsedMs();
    out.stats.matchMs = out.stats.scanMs;
    out.stats.totalMs = out.stats.scanMs;
    out.stats.threadsUsed = opt.threads;
    if (opt.liveTotal) opt.liveTotal->store(totalChunks, std::memory_order_relaxed);
    if (opt.liveScanned) opt.liveScanned->fetch_add(totalChunks, std::memory_order_relaxed);
    out.ok = true;
    if (progress) progress(kMatchFrac1, false, 0.0, 0.0);
}

// 分块路径的匹配锚点行上限（绝对区块 z 坐标；仅分块线程内临时设置，默认不限制）
thread_local int64_t g_anchorMaxAZ = INT64_MAX;

} // namespace

// ============================ 公开判定 ============================

bool SlimeEngine::isSlimeChunkJava(int64_t worldSeed, int chunkX, int chunkZ) noexcept
{
    return isSlimeJavaFast(worldSeed, static_cast<int32_t>(chunkX), static_cast<int32_t>(chunkZ));
}

bool SlimeEngine::isSlimeChunkBedrockMT(int chunkX, int chunkZ) noexcept
{
    return isSlimeBedrockFast(static_cast<int32_t>(chunkX), static_cast<int32_t>(chunkZ));
}

bool SlimeEngine::isSlimeChunk(Version v, int64_t worldSeed, int chunkX, int chunkZ) noexcept
{
    return (v == Version::Java) ? isSlimeChunkJava(worldSeed, chunkX, chunkZ)
                                : isSlimeChunkBedrockMT(chunkX, chunkZ);
}

// v3.5.15：整行批量判定（Java）。行基座只算一次；x 尾项仍逐个算（两次 32 位乘法），
// 但循环很紧、没有 std::function 间接调用，编译器能展开/向量化。
void SlimeEngine::fillSlimeRowJava(int64_t worldSeed, int cz, int cx0, int n, uint8_t* out) noexcept
{
    if (!out || n <= 0) return;
    const uint64_t rowBase = javaRowBase(worldSeed, static_cast<int32_t>(cz));
    // v3.15.5（单人农场 CPU 精确性能研究）：AVX2 可用时复用 fastjava 16-lane 内核，
    //   一次 16 区块；命中掩码再用 8-bit 展开表写成 0/1 字节。与下方标量实现逐位一致
    //   （同一 javaRowBase/javaSlimeFromTail 语义，fastjava 已有全量对拍与参考实现回归）。
    if (fastjava::available()) {
        // 8 bit → 8 字节展开表：table[b] 的第 i 个字节 = (b>>i)&1（小端写内存即按位序）。
        static const std::array<uint64_t, 256> kExpand = [] {
            std::array<uint64_t, 256> t{};
            for (int b = 0; b < 256; ++b) {
                uint64_t v = 0;
                for (int i = 0; i < 8; ++i) v |= static_cast<uint64_t>((b >> i) & 1) << (8 * i);
                t[static_cast<size_t>(b)] = v;
            }
            return t;
        }();
        uint64_t words[16];   // 1024 区块 / 批
        int done = 0;
        const int32_t bx0 = static_cast<int32_t>(cx0);
        while (done < n) {
            const int m = (std::min)(1024, n - done);
            fastjava::scanRowJava(rowBase, bx0 + done, m, words);
            const int nw = (m + 63) / 64;
            for (int w = 0; w < nw; ++w) {
                const uint64_t x = words[w];
                uint8_t* dst = out + done + w * 64;
                const int cnt = (std::min)(64, m - w * 64);
                int k = 0;
                for (; k + 8 <= cnt; k += 8) {
                    const uint64_t e = kExpand[static_cast<size_t>((x >> k) & 0xFFu)];
                    std::memcpy(dst + k, &e, sizeof(e));
                }
                for (; k < cnt; ++k) dst[k] = static_cast<uint8_t>((x >> k) & 1u);
            }
            done += m;
        }
        return;
    }
    int i = 0;
    for (; i + 4 <= n; i += 4) {
        out[i + 0] = javaSlimeFromTail(rowBase, javaXTail(static_cast<int32_t>(cx0 + i + 0))) ? 1 : 0;
        out[i + 1] = javaSlimeFromTail(rowBase, javaXTail(static_cast<int32_t>(cx0 + i + 1))) ? 1 : 0;
        out[i + 2] = javaSlimeFromTail(rowBase, javaXTail(static_cast<int32_t>(cx0 + i + 2))) ? 1 : 0;
        out[i + 3] = javaSlimeFromTail(rowBase, javaXTail(static_cast<int32_t>(cx0 + i + 3))) ? 1 : 0;
    }
    for (; i < n; ++i)
        out[i] = javaSlimeFromTail(rowBase, javaXTail(static_cast<int32_t>(cx0 + i))) ? 1 : 0;
}

// v3.15.5（单人农场 CPU 精确性能研究）：整行 64 位打包判定。
//   AVX2 路径把行长度向上取整到 16 的倍数再计算（多出的尾部区块只用于让 SIMD lane 齐整，
//   计算后按 n 掩掉），避免「尾块退回逐区块标量」在环形小窗口（17/25 区块）里的开销。
void SlimeEngine::fillSlimeRowJavaWords(int64_t worldSeed, int cz, int cx0, int n, uint64_t* outWords) noexcept
{
    if (!outWords || n <= 0) return;
    const uint64_t rowBase = javaRowBase(worldSeed, static_cast<int32_t>(cz));
    const int nw = (n + 63) / 64;
    if (fastjava::available()) {
        const int nRounded = (n + 15) & ~15;   // 16 的倍数（纯 AVX2 lane；≤ n+15）
        int done = 0;
        const int32_t bx0 = static_cast<int32_t>(cx0);
        while (done < nRounded) {
            const int m = (std::min)(1024, nRounded - done);
            fastjava::scanRowJava(rowBase, bx0 + done, m, outWords + done / 64);
            done += m;
        }
        // 尾字：清掉 [n, nw*64) 的位（nRounded ≤ n+15，最多影响最后一个字）。
        const int tailBits = n & 63;
        if (tailBits != 0) outWords[nw - 1] &= (1ULL << tailBits) - 1ULL;
        return;
    }
    for (int w = 0; w < nw; ++w) {
        uint64_t acc = 0;
        const int base = w * 64;
        const int cnt = (std::min)(64, n - base);
        for (int i = 0; i < cnt; ++i)
            if (javaSlimeFromTail(rowBase, javaXTail(static_cast<int32_t>(cx0 + base + i)))) acc |= 1ULL << i;
        outWords[w] = acc;
    }
}

// v3.10.10.1：基岩版整行批量判定 —— 与正常扫描同一 AVX2 批量内核（kBedrockBatch=64/@32 lane），
//   逐区块调用 isSlimeChunk 会慢 1~2 个数量级（best 模式曾因此 4M 区块耗时近 1 秒）。
void SlimeEngine::fillSlimeRowBedrock(int cz, int cx0, int n, uint8_t* out) noexcept
{
    int done = 0;
    while (done < n) {
        const int m = (std::min)(n - done, 4096);
        fastmt::bedrockSlimeScan(cx0 + done, cz, m, out + done, false);
        done += m;
    }
}

// ============================ 校验 ============================

std::string SlimeEngine::validate(const SearchOptions& o) noexcept
{
    // v3.3.9（任务书 1.1）：缓存构建模式沿用既有缓存语义（基岩版位图），Java 版不写缓存
    if (o.buildMode && o.version != Version::Bedrock) {
        return "缓存构建模式目前仅支持基岩版（缓存位图与既有缓存文件一致，Java 版不写缓存）。";
    }
    constexpr int kCoordLimit = 2147483547; // 2^31-100：图案宽度留余量
    const auto coordOk = [](int v) { return v >= -kCoordLimit && v <= kCoordLimit; };
    if (!coordOk(o.minX) || !coordOk(o.maxX) || !coordOk(o.minZ) || !coordOk(o.maxZ)) {
        return "区块坐标超出支持范围。";
    }
    if (o.minX > o.maxX || o.minZ > o.maxZ) {
        return "搜索范围无效：最小值不能大于最大值。";
    }
    const int64_t w = static_cast<int64_t>(o.maxX) - o.minX + 1;
    const int64_t h = static_cast<int64_t>(o.maxZ) - o.minZ + 1;
    // v3.1.1：移除面积/位图硬限制（整图搜索由分块路径处理），仅保留 int64 溢出护栏
    if (w > (1LL << 31) || h > (1LL << 31)) {
        return "搜索范围过大（单边超过 21 亿区块）。";
    }
    if (w * h > (1LL << 52)) {
        return "搜索范围过大（区块总数超出内部计数上限）。";
    }
    if (o.targetCount <= 0) {
        return "目标数量必须为正整数。";
    }
    if (o.pattern.empty()) return "图案为空，请先绘制图案。";
    if (o.pattern.rows() > 64 || o.pattern.cols() > 64) return "图案过大（行列不能超过 64）。";
    return std::string();
}

// ============================ 主流程 ============================

void SlimeEngine::run(const SearchOptions& optIn,
                      const std::atomic<bool>& cancel,
                      const ProgressFn& progress,
                      SearchOutcome& out) const noexcept
{
    SearchOptions normalized = optIn;
    const SearchOptions& opt = normalized;

    // v3.19.0（strict-backend）：严格 GPU 模式在调用任何 CPU 扫描/匹配前先校验提供者；
    // 缺失/不可用/非真实 GPU ⇒ 直接失败（不得借 gpuScanAttempted 等旧门禁绕过）。
    if (opt.gpuRequired) {
        std::string gpuErr;
        if (!strictGpuProviderReady(opt, gpuErr)) {
            out = SearchOutcome{};
            out.ok = false;
            out.error = gpuErr;
            out.gpuFallbackReason = gpuErr;
            return;
        }
    }

    // v3.3.7.2（任务书步骤 2 / P1-D）：经典路径也给出 cpu.sample / search.summary，
    // 使「慢搜索归因」在两种路径下都可用（分块路径的块级事件见 runChunked）。
    slime::perf::CpuSampler sampler;
    double cpu = 0.0, ws0 = 0.0;
    sampler.sample(&cpu, &ws0); // 建立基线（首次调用不产生数值）
    // ---- v3.8.6（流程优化）：严格图案的 GPU 流式匹配（顶层，整区一次调用）----
    //   仅当次级开关开启（SLIME_GPU_PATTERN=1）、GPU 可用、非缓存/非构建时启用；
    //   不再按区域大小或方向锁定自动回退 CPU，失败才回退。
    {
        const auto tPat0 = std::chrono::steady_clock::now();
        const auto patMs = [&tPat0]() {
            return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tPat0).count();
        };
        double tVariantMs = 0.0, tMatchMs = 0.0, tDedupeMs = 0.0;
        const int64_t x0p = opt.minX, z0p = opt.minZ;
        const int64_t Wp = static_cast<int64_t>(opt.maxX) - opt.minX + 1;
        const int64_t Hp = static_cast<int64_t>(opt.maxZ) - opt.minZ + 1;
        const int64_t totalChunksP = Wp * Hp;
        // v3.13.0：图案 GPU 流式目前只验证过 AMD（gfx 系列）。
        //   NVIDIA/Intel 默认仍走 CPU，避免未验证驱动上的正确性/性能回退。
        const bool amdPatternGpu = isAmdDevice(opt.gpuScan);
        // v3.16.x: 次级开关开启且 GPU 可用时不再按区域大小或方向锁定自动回退 CPU；
        // 无论旋转/小范围是否更慢都尝试 GPU 图案流式。仅 AMD 保留硬件验证保护。
        // v3.19.0: 严格 GPU 模式跳过这套旧门禁（环境开关 / AMD / 非缓存 / ≤32×32），
        //   由 runImpl 的 runStrictGpuPatternStage 统一走全 GPU 图案匹配。
        if (!opt.gpuRequired) {
        if (const char* patGpu = std::getenv("SLIME_GPU_PATTERN")) {
            if (*patGpu == '1' && amdPatternGpu && !opt.useCache &&
                !opt.buildMode && opt.gpuScan && opt.gpuScan->available()) {
                std::vector<VariantMasks> gpuVariants;
                gpuVariants.push_back(makeVariant(opt.pattern));
                if (!opt.directionLocked) {
                    Pattern rotated = opt.pattern;
                    for (int i = 0; i < 3; ++i) {
                        rotated = rotated.rotated();
                        gpuVariants.push_back(makeVariant(rotated));
                    }
                }
                // v3.17.2: a symmetric pattern produces identical rotation variants.
                // Drop exact duplicates before dispatch so a 1x1 (or square-symmetric)
                // pattern is treated as a single variant; its dense recovery then also
                // applies when the user has not locked direction.
                {
                    const auto sameVariant = [](const VariantMasks& a, const VariantMasks& b) {
                        return a.rows == b.rows && a.cols == b.cols &&
                               a.allIgnore == b.allIgnore && a.enf == b.enf && a.grn == b.grn;
                    };
                    std::vector<VariantMasks> unique;
                    unique.reserve(gpuVariants.size());
                    for (const VariantMasks& vm : gpuVariants) {
                        bool dup = false;
                        for (const VariantMasks& u : unique) {
                            if (sameVariant(vm, u)) {
                                dup = true;
                                break;
                            }
                        }
                        if (!dup) unique.push_back(vm);
                    }
                    gpuVariants.swap(unique);
                }
                tVariantMs = patMs();
                bool usable = !gpuVariants.empty();
                for (const VariantMasks& vm : gpuVariants) {
                    if (vm.rows < 1 || vm.rows > 32 || vm.cols < 1 || vm.cols > 32) usable = false;
                }
                if (usable) {
                    // v3.10.12.2：图案 GPU 流式命中上限提高到 400 万（与密度流式一致）——
                    //   100k² 2x2 图案命中约 100 万，旧上限 20 万会直接回退 CPU（3000 ms）。
                    // v3.10.12.3：固定 400 万容量（100k² 图案约 103 万命中；旧公式对 target=50 只有 100 万，刚好溢出回退）
                    int64_t cap = 4000000;
                    if (opt.gpuHostBudgetBytes > 0) {
                        cap = (std::max)(int64_t{ 256 },
                                         (std::min)(cap, opt.gpuHostBudgetBytes / 32));
                    }
                    TopNHeap heap(opt.targetCount);
                    // v3.8.7：单变体（方向锁定）时不会有跨变体重复，直接入堆即可 ——
                    //   实测 std::map 去重占了钩子时间的约 40%（6924 条 ≈ 2.9 ms）。
                    const bool singleVariant = (gpuVariants.size() == 1);
                    std::map<std::array<int, 4>, Scored> seenGpu;
                    int64_t foundGpu = 0;
                    int64_t variantBaseGpu = 0;
                    bool allOk = true;
                    bool anyVariant = false;
                    int64_t forcedFound = -1;
                    // v3.17.1: dense-pattern recovery. The full-range GPU run counts every
                    // hit on-device (no host hit array); the exact nearest N are then read
                    // from a small local window around the start point. A match outside the
                    // window is at least `boundary` away, so Nth < boundary proves global
                    // top-N completeness.
                    auto denseRecover = [&](const PatternMatchParams& base, int64_t anchorCount,
                                             std::vector<MatchResult>& resultOut) -> bool {
                        if (!singleVariant) return false;
                        std::string denseErr;
                        uint32_t totalHits = 0;
                        PatternMatchParams cp = base;
                        cp.maxResults = 1;
                        cp.countOnly = true;
                        cp.outTruncated = nullptr;
                        cp.outTotalHits = &totalHits;
                        std::vector<MatchResult> dummy;
                        if (!opt.gpuScan->matchPattern(cp, cancel, dummy, &denseErr)) return false;
                        if (totalHits == 0 || totalHits == 0xFFFFFFFFu) return false;
                        const double density =
                            static_cast<double>(totalHits) / static_cast<double>(anchorCount);
                        if (!(density > 0.0)) return false;
                        const double target =
                            static_cast<double>((std::max)(int64_t{ 1 }, opt.targetCount));
                        const double needArea = (std::max)(64.0, target * 8.0 / density);
                        int64_t R = (std::max)(
                            int64_t{ 32 },
                            static_cast<int64_t>(std::ceil(std::sqrt(needArea) * 0.5)) +
                                (std::max)(base.cols, base.rows));
                        const int64_t spanX = static_cast<int64_t>(base.axMax) - base.axMin + 1;
                        const int64_t spanZ = static_cast<int64_t>(base.azMax) - base.azMin + 1;
                        for (int iter = 0; iter < 10; ++iter) {
                            const int64_t x0 = (std::max)(static_cast<int64_t>(base.axMin),
                                                          opt.startX - R);
                            const int64_t x1 = (std::min)(static_cast<int64_t>(base.axMax),
                                                          opt.startX + R);
                            const int64_t z0 = (std::max)(static_cast<int64_t>(base.azMin),
                                                          opt.startZ - R);
                            const int64_t z1 = (std::min)(static_cast<int64_t>(base.azMax),
                                                          opt.startZ + R);
                            if (x0 > x1 || z0 > z1) return false;
                            const double expected = density * static_cast<double>(x1 - x0 + 1) *
                                                    static_cast<double>(z1 - z0 + 1);
                            if (expected > 2'000'000.0) {
                                R /= 2;
                                if (R < 8) return false;
                                continue;
                            }
                            const int64_t capLocal = (std::max)(
                                int64_t{ 4096 },
                                (std::min)(int64_t{ 4'000'000 },
                                           static_cast<int64_t>(expected * 8.0) + 1024));
                            PatternMatchParams lp = base;
                            lp.axMin = x0;
                            lp.axMax = x1;
                            lp.azMin = z0;
                            lp.azMax = z1;
                            lp.maxResults = capLocal;
                            bool localTruncated = false;
                            lp.outTruncated = &localTruncated;
                            std::vector<MatchResult> localRes;
                            if (!opt.gpuScan->matchPattern(lp, cancel, localRes, &denseErr)) return false;
                            if (localTruncated) return false;
                            TopNHeap localHeap(opt.targetCount);
                            for (const MatchResult& m : localRes) {
                                const int64_t off2x = 2 * static_cast<int64_t>(m.minX) +
                                                      (base.cols - 1) - 2 * opt.startX;
                                const int64_t off2z = 2 * static_cast<int64_t>(m.minZ) +
                                                      (base.rows - 1) - 2 * opt.startZ;
                                const int64_t d2 = off2x * off2x + off2z * off2z;
                                if (localHeap.full() && d2 > localHeap.worstD2()) continue;
                                const int64_t rank =
                                    (m.minX - base.axMin) * (base.azMax - base.azMin + 1) +
                                    (m.minZ - base.azMin);
                                localHeap.push(Scored{ m, 0.5 * std::sqrt(static_cast<double>(d2)),
                                                       rank, d2 });
                            }
                            double boundary = std::numeric_limits<double>::infinity();
                            const auto upd = [&](double v) {
                                if (v < boundary) boundary = v;
                            };
                            upd(static_cast<double>(opt.startX) -
                                ((static_cast<double>(x0) - 1.0) + (base.cols - 1) * 0.5));
                            upd(((static_cast<double>(x1) + 1.0) + (base.cols - 1) * 0.5) -
                                static_cast<double>(opt.startX));
                            upd(static_cast<double>(opt.startZ) -
                                ((static_cast<double>(z0) - 1.0) + (base.rows - 1) * 0.5));
                            upd(((static_cast<double>(z1) + 1.0) + (base.rows - 1) * 0.5) -
                                static_cast<double>(opt.startZ));
                            boundary = (std::max)(0.0, boundary);
                            if (localHeap.full() && localHeap.worstDist() < boundary - 1e-9) {
                                resultOut.clear();
                                for (const Scored& sc : localHeap.sorted())
                                    resultOut.push_back(sc.m);
                                forcedFound = static_cast<int64_t>(totalHits);
                                return true;
                            }
                            if (R >= (std::max)(spanX, spanZ)) return false;
                            R *= 2;
                        }
                        return false;
                    };
                    for (const VariantMasks& vm : gpuVariants) {
                        const int64_t axMaxV = x0p + Wp - vm.cols;
                        const int64_t azMaxV = z0p + Hp - vm.rows;
                        const int64_t nAxV = axMaxV - x0p + 1;
                        const int64_t nAzV = azMaxV - z0p + 1;
                        if (vm.allIgnore || axMaxV < x0p || azMaxV < z0p || cap <= 0) {
                            variantBaseGpu += (std::max)(int64_t{ 0 }, nAxV * nAzV);
                            continue;
                        }
                        anyVariant = true;
                        std::vector<uint32_t> en(static_cast<size_t>(vm.rows)), gr(static_cast<size_t>(vm.rows));
                        for (int r = 0; r < vm.rows; ++r) {
                            en[static_cast<size_t>(r)] = static_cast<uint32_t>(vm.enf[static_cast<size_t>(r)]);
                            gr[static_cast<size_t>(r)] = static_cast<uint32_t>(vm.grn[static_cast<size_t>(r)]);
                        }
                        slime::PatternMatchParams pp;
                        pp.version = opt.version;
                        pp.worldSeed = opt.worldSeed;
                        pp.axMin = x0p;
                        pp.axMax = axMaxV;
                        pp.azMin = z0p;
                        pp.azMax = azMaxV;
                        pp.rows = vm.rows;
                        pp.cols = vm.cols;
                        pp.enableMasks = en.data();
                        pp.greenMasks = gr.data();
                        pp.maxResults = cap;
                        bool gpuTruncated = false;
                        pp.outTruncated = &gpuTruncated;
                        std::vector<MatchResult> gpuRes;
                        std::string gerr;
                        const double mBefore = patMs();
                        bool mOk = opt.gpuScan->matchPattern(pp, cancel, gpuRes, &gerr);
                        if (mOk && gpuTruncated) {
                            if (singleVariant) {
                                std::vector<MatchResult> denseResults;
                                if (denseRecover(pp, nAxV * nAzV, denseResults)) {
                                    gpuRes = std::move(denseResults);
                                    gpuTruncated = false;
                                } else {
                                    mOk = false;
                                    gerr = "GPU hit cap exceeded; exact mode falls back to CPU";
                                }
                            } else {
                                mOk = false;
                                gerr = "GPU hit cap exceeded; exact mode falls back to CPU";
                            }
                        }
                        if (mOk && gpuTruncated) out.truncated = true;
                        tMatchMs += patMs() - mBefore;
                        if (!mOk) {
                            allOk = false;
                            if (opt.gpuRequired) {
                                if (cancel.load(std::memory_order_relaxed)) {
                                    out.cancelled = true;
                                    out.stats.totalMs = patMs();
                                    return;
                                }
                                out.ok = false;
                                out.cancelled = false;
                                out.error = "GPU 图案匹配失败，已停止（未回退 CPU）：" + gerr;
                                out.gpuFallbackReason = "GPU 图案匹配失败（未回退 CPU）：" + gerr;
                                out.stats.totalMs = patMs();
                                return;
                            }
                            if (std::getenv("SLIME_DEBUG")) {
                                std::fprintf(stderr, "[engine] GPU 图案流式不可用，回退 CPU：%s\n",
                                             gerr.c_str());
                            }
                            break;
                        }
                        for (const MatchResult& m : gpuRes) {
                            const int64_t off2x = 2 * static_cast<int64_t>(m.minX) + (vm.cols - 1) -
                                                  2 * static_cast<int64_t>(opt.startX);
                            const int64_t off2z = 2 * static_cast<int64_t>(m.minZ) + (vm.rows - 1) -
                                                  2 * static_cast<int64_t>(opt.startZ);
                            const int64_t d2 = off2x * off2x + off2z * off2z;
                            const double dist = 0.5 * std::sqrt(static_cast<double>(d2));
                            const int64_t rank =
                                variantBaseGpu + (m.minX - pp.axMin) * nAzV + (m.minZ - pp.azMin);
                            if (singleVariant) {
                                ++foundGpu;   // 命中总数必须完整统计（剪枝只影响是否入堆）
                                if (heap.full() && d2 > heap.worstD2()) continue;
                                heap.push(Scored{ m, dist, rank, d2 });
                                continue;
                            }
                            const std::array<int, 4> key{ m.minX, m.maxX, m.minZ, m.maxZ };
                            if (seenGpu.find(key) != seenGpu.end()) continue;
                            seenGpu.emplace(key, Scored{ m, dist, rank, d2 });
                        }
                        if (forcedFound >= 0) foundGpu = forcedFound;
                        variantBaseGpu += nAxV * nAzV;
                    }
                    tDedupeMs = patMs() - tMatchMs - tVariantMs;
                    if (allOk && anyVariant) {
                        out.gpuMatchUsed = true;
                        if (cancel.load(std::memory_order_relaxed)) {
                            out.cancelled = true;
                            out.stats.totalMs = patMs();
                            return;
                        }
                        if (!singleVariant) {
                            for (const auto& kv : seenGpu) {
                                ++foundGpu;
                                if (heap.full() && kv.second.d2 > heap.worstD2()) continue;
                                heap.push(kv.second);
                            }
                        }
                        for (const Scored& s : heap.sorted()) out.results.push_back(s.m);
                        out.totalFound = foundGpu;
                        out.stoppedEarly = false;
                        out.stats.scanMs = patMs();
                        out.stats.threadsUsed = opt.threads;
                        out.stats.scannedChunks = totalChunksP;
                        out.stats.matchMs = patMs();
                        out.stats.totalMs = patMs();
                        if (progress) progress(kMatchFrac1, false, 0.0, 0.0);
                        out.ok = true;
                        if (std::getenv("SLIME_DEBUG")) {
                            std::fprintf(stderr,
                                         "[engine] GPU 图案流式完成（顶层，%zu 变体）：命中 %lld，显示 %zu | "
                                         "变体构造 %.2f ms + 匹配 %.2f ms + 去重入堆 %.2f ms + 其他 %.2f ms | "
                                         "总计 %.2f ms\n",
                                         gpuVariants.size(), static_cast<long long>(foundGpu),
                                         out.results.size(), tVariantMs, tMatchMs, tDedupeMs,
                                         patMs() - tVariantMs - tMatchMs - tDedupeMs, patMs());
                        }
                        return;
                    }
                }
            }
        }
        }
    }

    runImpl(opt, cancel, progress, out, true);
    // 分块路径已在自己的收尾处写 search.summary（块级事件在那里），这里只在经典路径补一份
    if (out.chunkedPath) return;
    double cpuEnd = 0.0, cpuAllEnd = 0.0, wsEnd = 0.0;
    const bool sampled = sampler.sample(&cpuEnd, &cpuAllEnd, &wsEnd);
    const double peakMB = slime::IncidentLog::peakWorkingSetMB();
    if (slime::IncidentLog::logDir().empty()) return; // 未初始化日志则不做任何写入
    if (sampled) {
        slime::perf::cpuSample(static_cast<int64_t>(out.stats.totalMs), cpuEnd, wsEnd, peakMB);
    }
    slime::perf::memPeak(static_cast<int64_t>(out.stats.totalMs), peakMB, wsEnd);
    char buf[512];
    std::snprintf(buf, sizeof(buf),
                  "classic chunks=1 pruned=0 scanned=%lld/%lld results=%zu total=%.0fms scan=%.0fms "
                  "match=%.0fms fill=%.0fms rowsPerChunk=%lld cacheHitPoints=%lld cpuEnd=%.1f%% cpuAllEnd=%.0f%% cores=%d wsPeak=%.0fMB "
                  "conc=%d cacheWrite=0",
                  static_cast<long long>(out.stats.scannedChunks),
                  static_cast<long long>(opt.liveTotal ? opt.liveTotal->load(std::memory_order_relaxed) : 0),
                  out.results.size(), out.stats.totalMs, out.stats.scanMs, out.stats.matchMs,
                  out.stats.fillMs,
                  static_cast<long long>(opt.maxZ - opt.minZ + 1), out.cacheHitPoints,
                  sampled ? cpuEnd : 0.0, sampled ? cpuAllEnd : 0.0, slime::perf::logicalCores(), peakMB,
                  out.stats.threadsUsed);
    slime::perf::searchSummary(buf);
}
void SlimeEngine::runImpl(const SearchOptions& opt,
                          const std::atomic<bool>& cancel,
                          const ProgressFn& progress,
                          SearchOutcome& out,
                          bool allowChunk) const noexcept
{
    using clock = std::chrono::steady_clock;
    out = SearchOutcome();
    const auto t0 = clock::now();
    const auto elapsedMs = [&t0]() {
        return std::chrono::duration<double, std::milli>(clock::now() - t0).count();
    };

    // ---- 0. 校验与基础量 ----
    out.error = validate(opt);
    if (!out.error.empty()) return;
    if (cancel.load(std::memory_order_relaxed)) { out.cancelled = true; return; }

    // v3.19.0（strict-backend）：严格 GPU 模式的统一入口。
    //   * 先校验提供者（空/不可用/非真实 GPU ⇒ 在任何 CPU 扫描或匹配之前失败）；
    //   * 非构建模式：扫描 + 图案匹配全部由 GPU pattern_stream 完成，随后直接返回；
    //   * 构建模式不做匹配，继续走下方分块 GPU 扫描 + 写缓存路径。
    if (opt.gpuRequired) {
        std::string gpuErr;
        if (!strictGpuProviderReady(opt, gpuErr)) {
            out.ok = false;
            out.error = gpuErr;
            out.gpuFallbackReason = gpuErr;
            return;
        }
        if (!opt.buildMode) {
            runStrictGpuPatternStage(opt, cancel, progress, out);
            return;
        }
    }

    const Version version = opt.version;
    const int64_t worldSeed = opt.worldSeed;
    const bool useCache = (version == Version::Bedrock) && opt.useCache && (opt.cache != nullptr);
    if (std::getenv("SLIME_DEBUG")) {
        std::fprintf(stderr, "[engine] runImpl start cache=%d\n", useCache ? 1 : 0);
        std::fflush(stderr);
    }
    // v3.4.13：构建模式下工作线程读缓存必须与归并线程互斥（见 SearchOptions::cacheReadMu）
    const bool cacheReadOk = useCache;
    const bool cacheCovers = useCache && [&]() {
        std::unique_lock<std::mutex> lk;
        if (opt.cacheReadMu) lk = std::unique_lock<std::mutex>(*opt.cacheReadMu);
        return opt.cache->covers(opt.region());
    }();
    // v3.3.7.2（任务书步骤 3 / P0-C）：cacheWriteDisabled 由分块路径的准入控制置位
    // v3.3.9（任务书 1.2）：只有缓存构建模式收集条目；普通搜索一律只读缓存
    const bool collectNew = opt.buildMode && useCache && !cacheCovers && !opt.cacheWriteDisabled;

    const int64_t x0 = opt.minX, z0 = opt.minZ;
    const int64_t W = static_cast<int64_t>(opt.maxX) - opt.minX + 1;
    const int64_t H = static_cast<int64_t>(opt.maxZ) - opt.minZ + 1;
    const int64_t totalChunks = W * H;

    // v3.1.1：整图级/超大区域 → 有界内存的 z 分块执行（结果与单次路径一致）
    const int64_t wordEst = gridWordsEstimate(W, H);
    if (allowChunk && (wordEst > kClassicWordsLimit || forceChunkedEnv() || opt.buildMode ||
                    // v3.3.9（任务书 1.3 根因①）：「缓存 + 及时反馈」只在分块路径实现 ⇒
                    // 启用提前停止且带缓存时也走分块路径（否则中小范围永远走经典路径、特性永不触发）
                    (opt.stopAtTarget && opt.useCache && opt.cache != nullptr))) {
        runChunked(opt, cancel, progress, out);
        return;
    }

    int nthreads = opt.threads;
#ifdef _OPENMP
    if (nthreads <= 0) nthreads = omp_get_num_procs(); // 注意：不能用 omp_get_max_threads（会受此前 omp_set_num_threads 影响）
    nthreads = std::clamp(nthreads, 1, 1024);
    omp_set_num_threads(nthreads);
#else
    nthreads = 1;
#endif

    // ---- 1. 扫描阶段：生成区块位图 ----
    BitGrid grid;
    if (!grid.init(x0, z0, W, H)) {
        out.error = "内存不足，无法分配区块位图，请缩小范围。";
        return;
    }
    out.stats.threadsUsed = nthreads;
    const int64_t wpr = grid.wordsPerRow();

    // v3.13.5：同区域/种子/版本的判定位图复用。仅 CPU 精确路径且无缓存时启用，
    //   避免与缓存覆盖、GPU 全流式路径混用；位图本身与图案/阈值无关。
    bool bitmapReused = false;
    const bool bitmapReuseEligible = bitmapReuseEnabled() && !useCache && !opt.buildMode &&
                                     totalChunks <= kBitmapReuseMaxChunks &&
                                     (!opt.gpuScan || !opt.gpuScan->available());
    if (bitmapReuseEligible) {
        std::lock_guard<std::mutex> lk(bitmapReuseCache().mu);
        const auto& c = bitmapReuseCache();
        if (c.valid && c.version == version && c.seed == opt.worldSeed && c.x0 == x0 &&
            c.z0 == z0 && c.w == W && c.h == H && grid.copyWordsFrom(c.words)) {
            bitmapReused = true;
            if (std::getenv("SLIME_DEBUG")) {
                std::fprintf(stderr, "[engine] 复用上一次判定位图：%lldx%lld @ (%lld,%lld)\n",
                             static_cast<long long>(W), static_cast<long long>(H),
                             static_cast<long long>(x0), static_cast<long long>(z0));
                std::fflush(stderr);
            }
        }
    }

    // v3.2.0：GPU 可选加速。成功(1)则跳过下方 CPU 扫描块；0=失败回退 CPU；-1=取消
    // v3.3.7（P0-3）：扫描阶段的真实计数统一由本发射器累加（CPU/GPU 两条扫描路径共用）
    Emitter scanEm(progress, kScanFrac0, kScanFrac1, true, opt.liveScanned);
    // v3.3.7.2（任务书 1.2）：经典路径的总扫描量 = W×H（新区块数，无重叠）→ 同源分母。
    // 注意：**只有顶层调用**才写（分块路径的子块 runImpl 是块内局部范围，
    // 若也写入会把全局分母覆盖成「单块总量」——自检 16.2 已抓到过这个错误）。
    if (opt.liveTotal && allowChunk) {
        opt.liveTotal->store(totalChunks, std::memory_order_relaxed);
    }
    scanEm.report(0, totalChunks, 0.0, 0.0);
    std::vector<std::vector<std::pair<int, int>>> threadNew(static_cast<size_t>(nthreads));

    // ---- v3.3.8（任务 3+5 第 3 步）：**整行命中 ⇒ 直接用缓存位图该行（跳过填充判定）** ----
    // 条件：缓存里存在与本区域 **X 跨度完全相同**、且位图几何一致（wpr 相同）的声明；
    //       该行落在它的 Z 区间内。这样「填充（LCG/MT19937 逐点判定）」整行可省 —— E3 实测填充占墙钟约 47%。
    // 安全性：缓存索引可能在本轮运行中被剪枝/合并改写（分块路径 cacheWrite==cache），
    //       故每次按 idx 重新取指针并**校验矩形未变**；不一致就回退到正常计算（绝不复制错行）。
    struct FillRowSrc {
        size_t idx = 0;
        Rect rect{};
    };
    std::vector<FillRowSrc> fillRowSrcs;
    if (cacheReadOk && opt.cache != nullptr) {
        // v3.4.13：构造「缓存命中行来源」时整段持锁（读 ranges/bitmaps 向量本身）
        std::unique_lock<std::mutex> lk;
        if (opt.cacheReadMu) lk = std::unique_lock<std::mutex>(*opt.cacheReadMu);
        const std::vector<Rect>& crs = opt.cache->ranges();
        for (size_t i = 0; i < crs.size(); ++i) {
            if (crs[i].minX != x0 || crs[i].maxX != static_cast<int>(x0 + W - 1)) continue;
            int64_t wprC = 0, rowsC = 0;
            if (opt.cache->rangeBitmap(i, &wprC, &rowsC) == nullptr || wprC != wpr) continue;
            fillRowSrcs.push_back(FillRowSrc{ i, crs[i] });
        }
    }
    std::atomic<int64_t> skippedFillRows{ 0 };
    // v3.4.13：把缓存位图的一行**拷贝**到本线程缓冲（持锁期间完成），返回拷贝指针。
    //   此前返回的是缓存内部指针，既可能与归并线程的置位竞争，也会在向量重分配后失效。
    // 注意：runImpl 的填充在 OpenMP 线程里并行执行 ⇒ 该缓冲必须是**线程局部**的，
    //   否则多个线程会互相覆盖对方的行数据（v3.4.13 实测：命中缓存的搜索会读到错行）。
    static thread_local std::vector<uint64_t> cacheRowScratch;
    const auto fillFromCacheRow = [&](int64_t absZ) -> const uint64_t* {
        std::unique_lock<std::mutex> lk;
        if (opt.cacheReadMu) lk = std::unique_lock<std::mutex>(*opt.cacheReadMu);
        for (const FillRowSrc& s : fillRowSrcs) {
            if (absZ < s.rect.minZ || absZ > s.rect.maxZ) continue;
            // 校验该下标当前仍是同一矩形（防剪枝/合并导致的下标漂移）
            const std::vector<Rect>& now = opt.cache->ranges();
            if (s.idx >= now.size()) return nullptr;
            const Rect& cur = now[s.idx];
            if (cur.minX != s.rect.minX || cur.maxX != s.rect.maxX || cur.minZ != s.rect.minZ ||
                cur.maxZ != s.rect.maxZ) {
                return nullptr;
            }
            int64_t wprC = 0, rowsC = 0;
            const uint64_t* bits = opt.cache->rangeBitmap(s.idx, &wprC, &rowsC);
            if (bits == nullptr || wprC != wpr || rowsC <= 0) return nullptr;
            const uint64_t* row = bits + (absZ - cur.minZ) * wprC;
            cacheRowScratch.assign(row, row + wprC); // 持锁拷贝（wprC 为本图每行字数）
            return cacheRowScratch.data();
        }
        return nullptr;
    };

    int gpuStage = 0;
    std::string gpuStageErr;
    // v3.17.2：构建模式已由 runGpuScanStage 的 collectNew 支持（从 GPU 位图收集新条目），
    //   旧注释中的“构建一律走 CPU”门禁已移除；严格 GPU 模式下构建同样必须用 GPU 扫描。
    // v3.16.x: GPU 主开关开启且 GPU 可用时，不再按区域大小/是否更快自动切 CPU。
    std::vector<uint8_t> gpuCompletedRows;
    if (!bitmapReused && opt.gpuScan && opt.gpuScan->available()) {
        gpuStage = runGpuScanStage(opt, cancel, scanEm, grid, threadNew[0], gpuCompletedRows, gpuStageErr);
        if (gpuStage == 0 && std::getenv("SLIME_DEBUG")) {
            if (opt.gpuRequired) {
                std::fprintf(stderr, "[engine] GPU 扫描失败（严格模式，不回退 CPU）：%s\n",
                             gpuStageErr.c_str());
            } else {
                std::fprintf(stderr, "[engine] GPU 扫描不可用，回退 CPU：%s\n", gpuStageErr.c_str());
            }
            std::fflush(stderr);
        }
    }
    if (gpuStage < 0) { // v3.19.0：GPU 阶段被取消 ⇒ 直接返回，不再进入 CPU 扫描块
        out.cancelled = true;
        out.stats.totalMs = elapsedMs();
        return;
    }
    out.gpuScanUsed = (gpuStage == 1);
    if (gpuStage == 0) {
        out.gpuRowsResumed = static_cast<int64_t>(
            std::count(gpuCompletedRows.begin(), gpuCompletedRows.end(), uint8_t{ 1 }));
    }
    if (gpuStage == 0 && !gpuStageErr.empty() && out.gpuFallbackReason.empty()) {
        out.gpuFallbackReason = "扫描：" + gpuStageErr;
    }
    if (opt.gpuRequired && gpuStage == 0) {
        // v3.19.0（strict-backend）：不再依赖 gpuScanAttempted —— 入口已校验提供者，
        //   任何未走 GPU 的扫描结果（失败 / 被跳过）都必须失败，不能回退 CPU。
        if (cancel.load(std::memory_order_relaxed)) {
            out.cancelled = true;
            return;
        }
        out.ok = false;
        out.error = "GPU 扫描失败，已停止（严格 GPU 模式未回退 CPU）：" +
                    (gpuStageErr.empty() ? std::string("未知错误") : gpuStageErr);
        out.gpuFallbackReason = "GPU 扫描失败（未回退 CPU）：" + gpuStageErr;
        return;
    }
    if (gpuStage != 1) {
    // v3.1.0：x 尾项预计算表（Java 版，x 项与 z 无关，所有行共享），
    // 每区块扫描由“若干次 32 位回绕乘法”降为 1 次内存读取 + 1 次加法。
    // 宽度超过限值时退回即时计算（表本身会超出合理内存）。
    constexpr int64_t kXTableMaxCols = 1 << 21; // 2,097,152 列 → 16MB
    std::vector<uint64_t> xTailTable;
    const uint64_t* xTailPtr = nullptr;
    const bool javaVersion = (version == Version::Java);
    if (javaVersion && W <= kXTableMaxCols) {
        xTailTable.resize(static_cast<size_t>(W));
        for (int64_t xr = 0; xr < W; ++xr) {
            xTailTable[static_cast<size_t>(xr)] = javaXTail(static_cast<int32_t>(x0 + xr));
        }
        xTailPtr = xTailTable.data();
    }

    // 行执行顺序：智能范围模式按距起点近的行优先
    std::vector<int64_t> rowOrder(static_cast<size_t>(H));
    for (int64_t r = 0; r < H; ++r) rowOrder[static_cast<size_t>(r)] = r;
    if (opt.smartRange) {
        std::stable_sort(rowOrder.begin(), rowOrder.end(), [&](int64_t a, int64_t b) {
            const int64_t da = std::llabs(z0 + a - opt.startZ);
            const int64_t db = std::llabs(z0 + b - opt.startZ);
            if (da != db) return da < db;
            return (z0 + a) < (z0 + b);
        });
    }

    const int64_t rowBatch = std::max<int64_t>(1, kScanStride / std::max<int64_t>(1, W));
    const int64_t nTasks = (H + rowBatch - 1) / rowBatch;
    if (std::getenv("SLIME_DEBUG")) {
        std::fprintf(stderr, "[engine] grid ok rows=%lld wpr=%lld tasks=%lld nthreads=%d\n",
                     static_cast<long long>(H), static_cast<long long>(wpr),
                     static_cast<long long>(nTasks), nthreads);
        std::fflush(stderr);
    }

    std::atomic<int64_t> chunksDone{ 0 };

    // 行内“缓存覆盖/计算”分段结构
    struct XSeg { int64_t a, b; bool cached; };

    const auto scanOneRow = [&](int64_t absZ, std::vector<XSeg>& segs, std::vector<std::pair<int, int>>& localNew, bool wantNew) {
        // 构建 [0, W) 的完整分段（缓存覆盖部分 + 计算部分）
        segs.clear();
        std::vector<std::pair<int64_t, int64_t>> cis; // 缓存覆盖区间
        if (useCache) {
            // v3.13.8: merger thread may rewrite ranges/bitmaps; snapshot under the cache lock.
            std::unique_lock<std::mutex> rangesLk;
            if (opt.cacheReadMu) rangesLk = std::unique_lock<std::mutex>(*opt.cacheReadMu);
            for (const Rect& rc : opt.cache->ranges()) {
                if (absZ >= rc.minZ && absZ <= rc.maxZ) {
                    const int64_t a = std::max<int64_t>(0, static_cast<int64_t>(rc.minX) - x0);
                    const int64_t b = std::min<int64_t>(W, static_cast<int64_t>(rc.maxX) - x0 + 1);
                    if (a < b) cis.emplace_back(a, b);
                }
            }
            if (!cis.empty()) {
                std::sort(cis.begin(), cis.end());
                int64_t cur = 0;
                int64_t cA = cis.front().first, cB = cis.front().second;
                for (size_t i = 1; i < cis.size(); ++i) {
                    if (cis[i].first <= cB) { cB = std::max(cB, cis[i].second); }
                    else { if (cA > cur) segs.push_back(XSeg{ cur, cA, false }); segs.push_back(XSeg{ cA, cB, true }); cur = cB; cA = cis[i].first; cB = cis[i].second; }
                }
                if (cA > cur) segs.push_back(XSeg{ cur, cA, false });
                segs.push_back(XSeg{ cA, cB, true });
                cur = std::max(cur, cB);
                if (cur < W) segs.push_back(XSeg{ cur, W, false });
            }
        }
        if (segs.empty()) segs.push_back(XSeg{ 0, W, false });

        const int32_t cz = static_cast<int32_t>(absZ);
        const bool java = javaVersion;
        // 行基座（Java）：仅依赖 z 与种子，本行所有区块共享（v3.1.0）
        const uint64_t rowBase = java ? javaRowBase(worldSeed, cz) : 0;
        const uint64_t* tbl = java ? xTailPtr : nullptr;
        for (const XSeg& s : segs) {
            if (s.cached) {
                // v3.4.13：命中段的逐区块查询整段持锁（与归并线程互斥；段长通常远小于一行）
                std::unique_lock<std::mutex> lk;
                if (opt.cacheReadMu) lk = std::unique_lock<std::mutex>(*opt.cacheReadMu);
                for (int64_t xr = s.a; xr < s.b; ++xr) {
                    const int cx = static_cast<int>(x0 + xr);
                    const int czz = static_cast<int>(absZ);
                    if (opt.cache->isSlime(cx, czz)) grid.setSlime(x0 + xr, absZ);
                }
            } else if (java) {
                // v3.1.0：寄存器内累计判定位，整字(64 区块)写回，消除每区块内存读改写。
                // v3.6.16：整字落在段内时改走 AVX2 16-lane 内核（fastjava::slimeMask16），
                //   4 次调用凑满一个 64 位字；段边界上的残字仍走标量（结果逐位一致）。
                uint64_t* rowW = grid.rowBits(absZ);
                int64_t xr = s.a;
                const int64_t segEnd = s.b;
                if (tbl) {
                    if (kUseFastJava && kUseScanFastPath) {
                        // v3.6.20：把「对齐分支 + 逐字 min() + if(acc)」从热循环里摘出去：
                        //   前导残字 → 整字直路（无分支）→ 尾部残字。
                        while (xr < segEnd && (xr & 63) != 0) {
                            if (javaSlimeFromTail(rowBase, tbl[xr])) rowW[xr >> 6] |= 1ULL << (xr & 63);
                            ++xr;
                        }
                        const int64_t wEnd = segEnd & ~63LL;
                        const bool prof = kScanProfileOn;
                        const unsigned long long tProf0 = prof ? __rdtsc() : 0ULL;
                        const int64_t profXr0 = xr;
                        for (; xr < wEnd; xr += 64) {
                            if ((xr & 0x3FFF) == 0 && cancel.load(std::memory_order_relaxed)) return;
                            rowW[xr >> 6] |= fastjava::slimeMask64(rowBase, static_cast<int32_t>(x0 + xr));
                        }
                        if (prof) {
                            g_profKernelCycles.fetch_add(static_cast<int64_t>(__rdtsc() - tProf0),
                                                         std::memory_order_relaxed);
                            g_profKernelChunks.fetch_add(wEnd - profXr0, std::memory_order_relaxed);
                        }
                        for (; xr < segEnd; ++xr) {
                            if (javaSlimeFromTail(rowBase, tbl[xr])) rowW[xr >> 6] |= 1ULL << (xr & 63);
                        }
                    } else {
                        while (xr < segEnd) {
                            if (((xr - s.a) & 0x3FFF) == 0 && cancel.load(std::memory_order_relaxed)) return;
                            const int64_t wBase = xr & ~63LL;
                            const int64_t wEnd = std::min(segEnd, wBase + 64);
                            uint64_t acc = 0;
                            for (; xr < wEnd; ++xr)
                                acc |= static_cast<uint64_t>(javaSlimeFromTail(rowBase, tbl[xr])) << (xr & 63);
                            if (acc) rowW[wBase >> 6] |= acc;
                        }
                    }
                } else {
                    while (xr < segEnd) {
                        if (((xr - s.a) & 0x3FFF) == 0 && cancel.load(std::memory_order_relaxed)) return;
                        const int64_t xe = std::min(segEnd, (xr & ~63LL) + 64);
                        uint64_t acc = 0;
                        for (; xr < xe; ++xr) {
                            acc |= static_cast<uint64_t>(javaSlimeFromTail(rowBase, javaXTail(static_cast<int32_t>(x0 + xr)))) << (xr & 63);
                        }
                        if (acc) rowW[(xe - 1) >> 6] |= acc;
                    }
                }
            } else {
                // 基岩版：v3.3.0（3.4）AVX2 批量 MT19937 —— 一次判定 32 个连续区块
                // （AVX2 不可用时内核内部自动回退标量；结果与逐区块判定逐位一致，
                //   亦可用 SLIME_FORCE_SCALAR=1 强制标量做 A/B 对照）。
                const uint32_t czu = static_cast<uint32_t>(cz);
                int64_t xx = s.a;
                uint8_t batch[kBedrockBatch];
                while (xx < s.b) {
                    if (((xx - s.a) & 0x3FFF) == 0 && cancel.load(std::memory_order_relaxed)) return;
                    const int32_t n = static_cast<int32_t>(std::min<int64_t>(kBedrockBatch, s.b - xx));
                    fastmt::bedrockSlimeScan(static_cast<int32_t>(x0 + xx), cz, n, batch, false);
                    for (int32_t i = 0; i < n; ++i) {
                        if (!batch[i]) continue;
                        const int64_t ax = x0 + xx + i;
                        grid.setSlime(ax, absZ);
                        if (wantNew) {
                            localNew.emplace_back(static_cast<int>(ax), cz);
                        }
                    }
                    xx += n;
                }
            }
        }
    };

    const auto scanTask = [&](int64_t taskIdx) {
        if (cancel.load(std::memory_order_relaxed)) return;
        const int64_t rBegin = taskIdx * rowBatch;
        const int64_t rEnd = std::min(H, rBegin + rowBatch);
        int64_t done = 0;
        std::vector<XSeg> segs;
        std::vector<std::pair<int, int>> localNew;
        localNew.reserve(4096);
#ifdef _OPENMP
        const int tid = omp_get_thread_num();
#else
        const int tid = 0;
#endif
        bool wantNew = collectNew;
        for (int64_t ri = rBegin; ri < rEnd; ++ri) {
            if (cancel.load(std::memory_order_relaxed)) return;
            const int64_t r = rowOrder[static_cast<size_t>(ri)];
            if (!gpuCompletedRows.empty() && gpuCompletedRows[static_cast<size_t>(r)]) {
                done += W;
                continue;
            }
            const int64_t absZ = z0 + r;
            // v3.3.8（任务 3+5 第 3 步）：整行被缓存位图覆盖 ⇒ 直接 memcpy 该行，跳过填充判定
            // v3.3.9.1（任务书 1.2）：构建模式下**不做位图直取** —— 位图读取会与其它线程的归并
            // 并发访问同一个 CacheManager（无内部锁）⇒ 数据竞争；整块已覆盖的块在上层已跳过，
            // 剩余行重算即可（写入时由 setBit 去重，不会产生重复条目）。
            const uint64_t* cachedRow = opt.buildMode ? nullptr : fillFromCacheRow(absZ);
            // v3.3.9（任务书 1.4）：阶段指示 —— 本行来自缓存位图（缓存扫描）还是新判定（新区域扫描）
            if (opt.livePhase) opt.livePhase->store(cachedRow != nullptr ? 1 : 0, std::memory_order_relaxed);
            if (cachedRow != nullptr) {
                std::memcpy(grid.rowBits(absZ), cachedRow, static_cast<size_t>(wpr) * sizeof(uint64_t));
                skippedFillRows.fetch_add(1, std::memory_order_relaxed);
                done += W;
                continue; // 该行完全来自缓存 ⇒ 不收集新条目（与既有「命中段不收集」语义一致）
            }
            // v3.4.13：本块不负责收集的尾部行（属下一块锚点行域）⇒ 本行不收集条目
            const bool rowCollects =
                wantNew && !(absZ >= opt.collectSkipZ0 && absZ <= opt.collectSkipZ1);
            scanOneRow(absZ, segs, localNew, rowCollects);
            done += W;
        }
        chunksDone.fetch_add(done, std::memory_order_relaxed);
        if (!localNew.empty()) { // v3.4.13：收集与否已逐行判定（wantNew 仅作整块开关）
            auto& dst = threadNew[static_cast<size_t>(tid)];
            dst.insert(dst.end(), localNew.begin(), localNew.end());
        }
        const int64_t cd = chunksDone.load(std::memory_order_relaxed);
        const double el = elapsedMs();
        const double speed = el > 0.0 ? (static_cast<double>(cd) / el) * 1000.0 : 0.0;
        const double eta = speed > 1.0 ? (static_cast<double>(totalChunks - cd) / speed) : 0.0;
        scanEm.report(cd, totalChunks, speed, eta);
    };

    if (!bitmapReused) {
#ifdef _OPENMP
    if (nthreads > 1) {
#pragma omp parallel for schedule(dynamic, 4)
        for (int64_t t = 0; t < nTasks; ++t) {
            scanTask(t);
        }
    } else
#endif
    {
        for (int64_t t = 0; t < nTasks; ++t) scanTask(t);
    }
    }
    } // v3.2.0：CPU 扫描块结束（gpuStage==1 时跳过本块）

    if (cancel.load(std::memory_order_relaxed)) {
        out.cancelled = true;
        out.stats.totalMs = elapsedMs();
        return;
    }
    if (bitmapReused) {
        if (opt.liveScanned) opt.liveScanned->fetch_add(totalChunks, std::memory_order_relaxed);
        if (opt.liveTotal) opt.liveTotal->store(totalChunks, std::memory_order_relaxed);
        scanEm.report(totalChunks, totalChunks, 0.0, 0.0);
    }
    out.stats.scannedChunks = totalChunks;
    out.stats.scanMs = elapsedMs();
    if (!bitmapReused && bitmapReuseEligible && !cancel.load(std::memory_order_relaxed)) {
        std::lock_guard<std::mutex> lk(bitmapReuseCache().mu);
        auto& c = bitmapReuseCache();
        c.valid = true;
        c.version = version;
        c.seed = opt.worldSeed;
        c.x0 = x0;
        c.z0 = z0;
        c.w = W;
        c.h = H;
        grid.copyWordsTo(c.words);
    }
    if (kScanProfileOn && g_profGpuChunks.load(std::memory_order_relaxed) > 0) {
        const int64_t ck = g_profGpuChunks.load(std::memory_order_relaxed);
        const int64_t sc = g_profGpuScanCycles.load(std::memory_order_relaxed);
        const int64_t ic = g_profGpuIntegrateCycles.load(std::memory_order_relaxed);
        std::fprintf(stderr, "[profile-gpu] 内核+回读 %.3f ns/区块 | 逐行集成 %.3f ns/区块 | 区块 %lld\n",
                     sc / 4.4 / static_cast<double>(ck), ic / 4.4 / static_cast<double>(ck),
                     static_cast<long long>(ck));
        g_profGpuScanCycles.store(0, std::memory_order_relaxed);
        g_profGpuIntegrateCycles.store(0, std::memory_order_relaxed);
        g_profGpuChunks.store(0, std::memory_order_relaxed);
    }
    if (kScanProfileOn) {
        const int64_t cyc = g_profKernelCycles.load(std::memory_order_relaxed);
        const int64_t chk = g_profKernelChunks.load(std::memory_order_relaxed);
        const double ghz = 4.4;   // 5600 典型全核/单核睿频，仅用于换算
        std::fprintf(stderr, "[profile] 行内核: %.3f ns/区块（%.2f 周期/区块，%lld 区块），扫描总 %.3f ns/区块\n",
                     chk > 0 ? cyc / ghz / static_cast<double>(chk) : 0.0,
                     chk > 0 ? static_cast<double>(cyc) / static_cast<double>(chk) : 0.0,
                     static_cast<long long>(chk),
                     out.stats.scannedChunks > 0 ? out.stats.scanMs * 1e6 / static_cast<double>(out.stats.scannedChunks) : 0.0);
        g_profKernelCycles.store(0, std::memory_order_relaxed);
        {
            std::fprintf(stderr, "[profile] 命中记录：入榜 %lld 次，剪枝 %lld 次\n",
                         static_cast<long long>(g_profHits.load(std::memory_order_relaxed)),
                         static_cast<long long>(g_profPruned.load(std::memory_order_relaxed)));
            g_profHits.store(0, std::memory_order_relaxed);
            g_profPruned.store(0, std::memory_order_relaxed);
        }
        g_profKernelChunks.store(0, std::memory_order_relaxed);
        std::fflush(stderr);
    }
    // v3.3.8（任务 3+5 第 3 步）：统计「整行由缓存位图直取」的填充点数（计数口径不变）
    out.cacheHitPoints = skippedFillRows.load(std::memory_order_relaxed) * W;
    out.cacheFillSkipped = (skippedFillRows.load(std::memory_order_relaxed) >= H);
    if (std::getenv("SLIME_DEBUG")) {
        std::fprintf(stderr, "[engine] scan done rows=%lld collectNew=%d fillSkippedRows=%lld\n",
                     static_cast<long long>(H), collectNew ? 1 : 0,
                     static_cast<long long>(skippedFillRows.load(std::memory_order_relaxed)));
        std::fflush(stderr);
    }
    if (collectNew) {
        for (auto& v : threadNew) {
            out.newCacheChunks.insert(out.newCacheChunks.end(), v.begin(), v.end());
        }
        if (std::getenv("SLIME_DEBUG")) {
            std::fprintf(stderr, "[engine] newCache merged=%zu\n", out.newCacheChunks.size());
            std::fflush(stderr);
        }
    }
    scanEm.finish(); // 0.75
    out.stats.fillMs = out.stats.scanMs; // v3.3.8（E3）：填充阶段 = 扫描/判定阶段

    // v3.3.9（任务书 1.1）：缓存构建模式 —— 只做史莱姆判定 + 写缓存，**跳过整个匹配阶段**
    //（这就是「应比搜索快 3~4 倍」的来源；也是唯一允许写缓存的模式，见 1.2）。
    // 计数口径：整行由缓存位图直取的行不计入「本次新记录」，只计入「已覆盖跳过」。
    if (opt.buildMode) {
        const int64_t coveredRows = skippedFillRows.load(std::memory_order_relaxed);
        const int64_t recorded = (H - coveredRows) * W;
        if (opt.liveRecorded) opt.liveRecorded->fetch_add(recorded, std::memory_order_relaxed);
        if (opt.liveSkippedCovered) opt.liveSkippedCovered->fetch_add(coveredRows * W, std::memory_order_relaxed);
        out.stats.windowsEvaluated = 0;
        out.stats.matchMs = 0.0;
        out.stats.totalMs = elapsedMs();
        out.ok = !cancel.load(std::memory_order_relaxed);
        if (cancel.load(std::memory_order_relaxed)) out.cancelled = true;
        return;
    }

    // v3.3.8（任务 6 / E3-1「只填充」）：调试开关 —— 只测填充阶段，跳过整个匹配阶段。
    // 仅用于收益分解实验（不改产品行为）：设置了 SLIME_FILL_ONLY 时结果集为空、windowsEvaluated=0。
    if (std::getenv("SLIME_FILL_ONLY")) {
        out.stats.windowsEvaluated = 0;
        out.stats.matchMs = out.stats.fillMs;
        out.stats.totalMs = elapsedMs();
        out.ok = !cancel.load(std::memory_order_relaxed);
        if (cancel.load(std::memory_order_relaxed)) out.cancelled = true;
        return;
    }

    // ---- 2. 匹配阶段（严格图案） ----
    std::vector<VariantMasks> variants;
    variants.push_back(makeVariant(opt.pattern));
    if (!opt.directionLocked) {
        Pattern p = opt.pattern;
        for (int i = 0; i < 3; ++i) {
            p = p.rotated();
            variants.push_back(makeVariant(p));
        }
    }

    // 窗口锚点范围（各变体）
    struct AD { int64_t axMin, axMax, azMin, azMax, nAx, nAz; };
    std::vector<AD> dims;
    int64_t totalWindows = 0;
    const auto addDims = [&](int64_t wSize, int64_t hSize) {
        AD d;
        d.axMin = x0;
        d.axMax = static_cast<int64_t>(opt.maxX) - wSize + 1;
        d.azMin = z0;
        d.azMax = static_cast<int64_t>(opt.maxZ) - hSize + 1;
        d.nAx = std::max<int64_t>(0, d.axMax - d.axMin + 1);
        d.nAz = std::max<int64_t>(0, d.azMax - d.azMin + 1);
        totalWindows += d.nAx * d.nAz;
        dims.push_back(d);
    };
    for (const auto& v : variants) addDims(v.cols, v.rows);

    Emitter matchEm(progress, kMatchFrac0, kMatchFrac1, false);
    TopNHeap heap(opt.targetCount);
    bool earlyStop = false;
    // v3.10.5（用户反馈：数量够就停没生效）：提前停止只有在「先扫近处」时才有意义。
    // v3.10.10.2：图案模式仅按用户勾选「由近及远」排序行 —— 自动排序会禁掉图案 AVX2 快路径。
    const bool smartOrder = opt.smartRange;
    std::atomic<int64_t> winDone{ 0 };

    // 去重集合（仅旋转模式需要；哈希集避免 O(n²) 线性查找）
    struct QuadKey {
        int a, b, c, d;
        bool operator==(const QuadKey& o) const noexcept { return a == o.a && b == o.b && c == o.c && d == o.d; }
    };
    struct QuadHash {
        size_t operator()(const QuadKey& k) const noexcept
        {
            uint64_t h = static_cast<uint64_t>(static_cast<uint32_t>(k.a));
            h = h * 0x100000001B3ULL ^ static_cast<uint64_t>(static_cast<uint32_t>(k.b));
            h = h * 0x100000001B3ULL ^ static_cast<uint64_t>(static_cast<uint32_t>(k.c));
            h = h * 0x100000001B3ULL ^ static_cast<uint64_t>(static_cast<uint32_t>(k.d));
            return static_cast<size_t>(h);
        }
    };
    std::unordered_set<QuadKey, QuadHash> seen;

    const auto reportWin = [&](int64_t doneWin) {
        winDone.store(doneWin, std::memory_order_relaxed);
        matchEm.report(doneWin, totalWindows, 0.0, 0.0);
    };

    int64_t variantBase = 0;
    int64_t globalWinDone = 0;
    int64_t totalFound = 0;

    for (size_t vi = 0; vi < dims.size() && !earlyStop; ++vi) {
        if (variants[vi].allIgnore) { variantBase += dims[vi].nAx * dims[vi].nAz; continue; }
        const AD& d = dims[vi];
        if (d.nAx <= 0 || d.nAz <= 0) { variantBase += 0; continue; }
        const int wSize = variants[vi].cols;
        const int hSize = variants[vi].rows;

        // 锚点空间起点（窗口中心对准查询起点）
        const double sxA = static_cast<double>(opt.startX) - (wSize - 1) / 2.0;
        const double szA = static_cast<double>(opt.startZ) - (hSize - 1) / 2.0;

        // 行顺序（v3.1.1：分块路径经 g_anchorMaxAZ 限制本块锚点行域）
        std::vector<int64_t> azRows;
        azRows.reserve(static_cast<size_t>(d.nAz));
        for (int64_t i = 0; i < d.nAz; ++i) {
            const int64_t az = d.azMin + i;
            if (az <= g_anchorMaxAZ) azRows.push_back(az);
        }
        // 严格图案 + 提前停止时保持「逐行按距离」排序（行带排序会改变提前停止的截断点，
        //   与参考实现的最近 N 名不一致）。
        if (smartOrder && !opt.stopAtTarget) {
            // v3.9.2：智能范围按「行带」排序（带高 = smartBandRows()，与滑窗块严格对齐）。
            //   带内连续升序 ⇒ 行带内可直接推进；带间按「带到起点的距离」由近到远。
            const int64_t smartBand = smartBandRows();
            std::vector<std::pair<double, std::vector<int64_t>>> bands;
            for (size_t i = 0; i < azRows.size(); i += static_cast<size_t>(smartBand)) {
                const size_t j = (std::min)(azRows.size(), i + static_cast<size_t>(smartBand));
                std::vector<int64_t> b(azRows.begin() + static_cast<std::ptrdiff_t>(i),
                                       azRows.begin() + static_cast<std::ptrdiff_t>(j));
                const double lo = static_cast<double>(b.front());
                const double hi = static_cast<double>(b.back());
                double d = 0.0;
                if (szA < lo) d = lo - szA;
                else if (szA > hi) d = szA - hi;
                bands.emplace_back(d, std::move(b));
            }
            std::stable_sort(bands.begin(), bands.end(),
                             [](const auto& x, const auto& y) { return x.first < y.first; });
            azRows.clear();
            for (const auto& bd : bands) azRows.insert(azRows.end(), bd.second.begin(), bd.second.end());
        }

        const auto windowsDoneRow = d.nAx;
        bool rowCancelled = false;

        // v3.3.6（任务书 三/调整 3）：实时命中计数（relaxed 原子自增，不参与判定）
        // v3.8.0：改成线程本地累加 + 每 64 次批量提交 —— 命中密集时原来每个命中都要打一次
        //   全局原子变量，12 线程会互相踩缓存行（实测命中成本 ~125 ns 的主要来源之一）。
        int64_t livePending = 0;
        const auto bumpLiveMatches = [&]() {
            // v3.14.1：4096 的批大小会让低命中搜索整段显示 0，直到结束才一次性跳变；
            //   改为 64，代价是每 64 次命中一次原子累加，进度数字更可信。
            if (opt.liveMatches && ++livePending >= 64) {
                opt.liveMatches->fetch_add(livePending, std::memory_order_relaxed);
                livePending = 0;
            }
        };

        // v3.8.0：命中记录路径重写（原实现每次命中约 125 ns，是命中密集场景的主要成本）：
        //   1) 先用「整数平方距离」判断能不能进榜，不能就直接返回（省掉 hypot / MatchResult / 堆操作）；
        //   2) hypot 只在真正要入堆时算；
        //   3) 实时命中计数改线程本地批量提交（见 bumpLiveMatches）。
        const auto recordMatchAt = [&](int64_t az, int64_t xa, TopNHeap& h, int64_t& foundCnt) {
            const int64_t rank = variantBase + (xa - d.axMin) * d.nAz + (az - d.azMin);
            // 候选窗口中心相对起点的 2 倍偏移（一定是整数：中心带 .0 或 .5）
            const int64_t off2x = static_cast<int64_t>(xa * 2 + (wSize - 1)) -
                                  2 * static_cast<int64_t>(opt.startX);
            const int64_t off2z = static_cast<int64_t>(az * 2 + (hSize - 1)) -
                                  2 * static_cast<int64_t>(opt.startZ);
            const int64_t d2 = off2x * off2x + off2z * off2z;
            const bool dedupe = !opt.directionLocked;
            if (!dedupe && h.full() && d2 > h.worstD2()) {
                ++foundCnt;          // 不影响命中总数统计
                bumpLiveMatches();
                if (kScanProfileOn) g_profPruned.fetch_add(1, std::memory_order_relaxed);
                return;              // 进不了榜：跳过 hypot / 结果构造 / 堆操作
            }
            if (kScanProfileOn) g_profHits.fetch_add(1, std::memory_order_relaxed);
            const double dist = 0.5 * std::sqrt(static_cast<double>(d2));
            MatchResult mr;
            mr.minX = static_cast<int>(xa);
            mr.maxX = static_cast<int>(xa + wSize - 1);
            mr.minZ = static_cast<int>(az);
            mr.maxZ = static_cast<int>(az + hSize - 1);
            Scored sc{ mr, dist, rank, d2 };
            if (opt.directionLocked) {
                h.push(sc);
                ++foundCnt;
                bumpLiveMatches();
            } else {
                const QuadKey key{ mr.minX, mr.maxX, mr.minZ, mr.maxZ };
                if (seen.insert(key).second) {
                    h.push(sc);
                    ++foundCnt;
                    bumpLiveMatches();
                }
            }
        };

        // 单行内逐锚点判定（智能范围路径用；逐行按距离由内向外）
        const auto emitMatchAt = [&](int64_t az, int64_t xa, TopNHeap& h, int64_t& foundCnt) {
            const VariantMasks& v = variants[vi];
            for (int rr = 0; rr < v.rows; ++rr) {
                const uint64_t seg = grid.segmentBits(az + rr, xa, v.cols);
                if ((seg & v.enf[static_cast<size_t>(rr)]) != v.grn[static_cast<size_t>(rr)]) return;
            }
            recordMatchAt(az, xa, h, foundCnt);
        };

        // v3.3.0（3.2）：严格匹配 AVX2 位并行 —— 行内 4 个连续窗口一次判定。
        // 注意：标量实现带“首行不符即退出”的早退，在低行通过率（如全绿密集图案）下极快；
        // SIMD 批处理放弃早退，仅在“行多且每行约束少（行通过率高）”时占优。
        // 因此默认按图案特征自适应，可用 SLIME_AVX2_STRICT=0/1 强制。
        const bool avx2 = cpuHasAvx2();
        const bool strictSimdOk = [&]() {
            if (!(avx2 && !smartOrder)) return false;
            const char* env = std::getenv("SLIME_AVX2_STRICT");
            // 默认关闭：标量内联路径带“首个不符行即退出”的早退，实测普遍快于 SIMD 批处理；
            // 仅在显式要求（=1）时启用 SIMD（用于特定图案/对照测试）。
            if (!env || *env != '1') return false;
            const VariantMasks& v = variants[vi];
            return v.rows >= 8;
        }();
        const auto evalStrictRowSimd = [&](int64_t az, TopNHeap& h, int64_t& foundCnt) {
            const VariantMasks& v = variants[vi];
            const int rows = v.rows;
            const int cols = v.cols;
            const uint64_t colMask = (cols >= 64) ? ~0ULL : ((1ULL << cols) - 1ULL);
            const int wpr = static_cast<int>(grid.wordsPerRow());
            const uint64_t* rp[64];
            for (int rr = 0; rr < rows; ++rr) rp[rr] = grid.rowBits(az + rr);
            static thread_local std::vector<unsigned char> tFlags;
            const size_t nFlags = static_cast<size_t>(d.axMax - d.axMin + 1);
            if (tFlags.size() < nFlags) tFlags.resize(nFlags);
            strictRowAvx2(rp, v.enf.data(), v.grn.data(), rows, wpr, static_cast<int>(x0),
                          static_cast<int>(d.axMin), static_cast<int>(d.axMax), colMask, tFlags.data());
            for (size_t i = 0; i < nFlags; ++i) {
                if (tFlags[i]) recordMatchAt(az, d.axMin + static_cast<int64_t>(i), h, foundCnt);
            }
        };
        // v3.3.0（3.2 之二）：严格匹配「字级位并行」判定 —— 一次 64 个锚点。
        //
        // 原理：图案行 rr 的约束可写成 (窗口位 & enf[rr]) == grn[rr]；对 64 个连续锚点，
        // 第 cc 列的位向量 = 该行位图整体右移 (锚点基址 + cc) 后的同一字（跨字用两个字拼接），
        // 因此每个受约束列只需 1 次移位 + 1 次与/与非，再对行做与即可得到 64 个锚点的命中掩码。
        // 成本 ≈ 受约束列数 × 图案行数 × ~3 次 64 位运算 / 64 锚点（2×2 全绿 ≈ 0.2 op/锚点），
        // 显著低于标量早退路径的“每锚点至少 1 次位段取值 + 比较”，且无需 AVX2（纯 64 位运算）。
        // 与标量路径结果逐位一致（单元测试 [3][9][16] 全量对照），可用 SLIME_BITS_STRICT=0 关闭。
        const bool bitsStrictOk = [&]() {
            // v3.10.12.2：允许「由近及远」排序下也走字级位并行快路径 —— 它按行独立评估，
            //   与行顺序无关；旧限制导致图案 + 智能范围从 ~92 ms 掉到 ~557 ms。
            const VariantMasks& v = variants[vi];
            if (v.cols > 64 || v.rows < 1 || v.rows > 64) return false;
            if (v.allIgnore) return false;
            const char* env = std::getenv("SLIME_BITS_STRICT");
            if (env && *env == '0') return false;
            return true;
        }();
        const auto evalStrictRowBits = [&](int64_t az, TopNHeap& h, int64_t& foundCnt) {
            const VariantMasks& v = variants[vi];
            const int rows = v.rows;
            const int cols = v.cols;
            const int64_t wpr = static_cast<int64_t>(grid.wordsPerRow());
            const uint64_t* rp[64];
            for (int rr = 0; rr < rows; ++rr) rp[rr] = grid.rowBits(az + rr);
            // 每行受约束列（enf 中的置位），预先把列号列表缓存（避免逐字重复扫描）
            const int64_t relMin = d.axMin - x0;
            const int64_t relMax = d.axMax - x0;
            const int64_t wBegin = relMin >> 6;
            const int64_t wEnd = relMax >> 6;
            const uint64_t tailMask = (relMax & 63) == 63 ? ~0ULL : ((1ULL << ((relMax & 63) + 1)) - 1ULL);
            // v3.6.20：全绿矩形（所有行都是同一段连续绿、且无白格）时，把「逐列移位 AND」
            //   换成「倍增前缀 AND」（log2 L 次移位），大图案可省数倍工作。
            bool runFast = false;
            int rc0 = 0, rlen = 0;
            // v3.6.20：连续绿长度 >= 16 时倍增才划算（12x12 实测会慢 13%，16x16 起变快）
            constexpr int kRunFastMinLen = 16;
            {
                const uint64_t e0 = v.enf[0];
                bool uniform = (e0 != 0);
                for (int rr = 1; rr < rows && uniform; ++rr) {
                    const uint64_t e = v.enf[static_cast<size_t>(rr)];
                    if (e != e0 || (v.grn[static_cast<size_t>(rr)] & e) != e) uniform = false;
                }
                static const bool runFastEnabled = []
                {
                    const char* e = std::getenv("SLIME_RUN_FAST");
                    return !(e && *e == '0');
                }();
                if (runFastEnabled && uniform && (v.grn[0] & e0) == e0 && cols <= 64) {
                    int c0 = 0;
                    while (c0 < cols && ((e0 >> c0) & 1ULL) == 0) ++c0;
                    int c1 = c0;
                    while (c1 + 1 < cols && ((e0 >> (c1 + 1)) & 1ULL) != 0) ++c1;
                    if (c0 < cols && c1 + 1 <= 64) {
                        const int len = c1 - c0 + 1;
                        const uint64_t want = (len >= 64) ? ~0ULL : (((1ULL << len) - 1ULL) << c0);
                        if (e0 == want && len >= kRunFastMinLen) {
                            runFast = true;
                            rc0 = c0;
                            rlen = len;
                        }
                    }
                }
            }
            for (int64_t w = wBegin; w <= wEnd; ++w) {
                uint64_t acc = ~0ULL;
                if (runFast) {
                    for (int rr = 0; rr < rows && acc; ++rr) {
                        const uint64_t* row = rp[rr];
                        // 128 位窗口（从 rc0 开始），保证逻辑右移时能跨字取到下一字的位
                        const uint64_t r0 = row[w];
                        const uint64_t r1 = (w + 1 < wpr) ? row[w + 1] : 0ULL;
                        const uint64_t r2 = (w + 2 < wpr) ? row[w + 2] : 0ULL;
                        uint64_t lo, hi;
                        if (rc0 == 0) {
                            lo = r0;
                            hi = r1;
                        } else {
                            lo = (r0 >> rc0) | (r1 << (64 - rc0));
                            hi = (r1 >> rc0) | (r2 << (64 - rc0));
                        }
                        const auto shrAnd = [&](int k) {
                            uint64_t slo, shi;
                            if (k < 64) {
                                slo = (lo >> k) | (hi << (64 - k));
                                shi = hi >> k;
                            } else {
                                slo = hi >> (k - 64);
                                shi = 0ULL;
                            }
                            lo &= slo;
                            hi &= shi;
                        };
                        int k = 1;
                        while (k * 2 <= rlen) {
                            shrAnd(k);
                            k *= 2;
                        }
                        if (k < rlen) shrAnd(rlen - k);
                        acc &= lo;
                    }
                } else {
                for (int rr = 0; rr < rows && acc; ++rr) {
                    const uint64_t e = v.enf[static_cast<size_t>(rr)];
                    if (!e) continue;
                    const uint64_t* row = rp[rr];
                    uint64_t ok = ~0ULL;
                    for (int cc = 0; cc < cols; ++cc) {
                        if (((e >> cc) & 1ULL) == 0) continue;
                        const int64_t sw = w + (cc >> 6);
                        const int sh = cc & 63;
                        uint64_t bits;
                        if (sh == 0) {
                            bits = (sw < wpr) ? row[sw] : 0ULL;
                        } else {
                            bits = (sw < wpr) ? (row[sw] >> sh) : 0ULL;
                            if (sw + 1 < wpr) bits |= row[sw + 1] << (64 - sh);
                        }
                        if (((v.grn[static_cast<size_t>(rr)] >> cc) & 1ULL) != 0) ok &= bits;
                        else ok &= ~bits;
                    }
                    acc &= ok;
                }
                }
                if (w == wBegin) acc &= ~((1ULL << (relMin & 63)) - 1ULL); // 起始锚点之前的位置
                if (w == wEnd) acc &= tailMask;                            // 结束锚点之后的位置
                while (acc) {
                    const int b = std::countr_zero(acc);
                    const int64_t xa = x0 + (w << 6) + b;
                    recordMatchAt(az, xa, h, foundCnt);
                    acc &= acc - 1;
                }
            }
        };

        const auto evalRow = [&](int64_t az, TopNHeap& h, int64_t& foundCnt) {
            int64_t inRow = 0;
            const VariantMasks& v = variants[vi];
            const int rows = v.rows;
            const int cols = v.cols;
            const uint64_t* enf = v.enf.data();
            const uint64_t* grn = v.grn.data();
            if (smartOrder) {
                // 智能范围（中心向两侧）：保留通用路径
                int64_t lo = std::max(d.axMin, static_cast<int64_t>(std::llround(sxA)));
                int64_t hi = lo;
                emitMatchAt(az, lo, h, foundCnt);
                ++inRow;
                while (hi < d.axMax || lo > d.axMin) {
                    if (hi < d.axMax) { ++hi; emitMatchAt(az, hi, h, foundCnt); ++inRow; }
                    if (lo > d.axMin) { --lo; emitMatchAt(az, lo, h, foundCnt); ++inRow; }
                    if ((inRow & 0x3FFF) == 0 && cancel.load(std::memory_order_relaxed)) break;
                }
            } else {
                // 光栅顺序：行内联判定（命中才记录，避免逐窗函数调用开销）
                for (int64_t xa = d.axMin; xa <= d.axMax; ++xa) {
                    bool ok = true;
                    for (int rr = 0; rr < rows; ++rr) {
                        const uint64_t seg = grid.segmentBits(az + rr, xa, cols);
                        if ((seg & enf[rr]) != grn[rr]) {
                            ok = false;
                            break;
                        }
                    }
                    if (ok) recordMatchAt(az, xa, h, foundCnt);
                    if ((++inRow & 0x3FFF) == 0 && cancel.load(std::memory_order_relaxed)) break;
                }
            }
        };

        const auto evalRowSel = [&](int64_t az, TopNHeap& h, int64_t& foundCnt) {
            if (bitsStrictOk) {
                evalStrictRowBits(az, h, foundCnt); // v3.3.0：字级位并行（一次 64 锚点）
            } else if (strictSimdOk) {
                evalStrictRowSimd(az, h, foundCnt);
            } else {
                evalRow(az, h, foundCnt);
            }
        };

        // v3.2.0：行并行匹配。v3.9.3：允许与提前停止同时使用 —— 单位（行块）分批并行，
        //   每批结束后用与顺序路径完全相同的无损下界做一次早停判定。
        const bool parallelOk = dims.size() == 1 && nthreads > 1 &&
                                static_cast<int64_t>(azRows.size()) >= static_cast<int64_t>(nthreads) * 2;
        if (parallelOk) {
            const int nw = static_cast<int>(std::min<int64_t>(nthreads, azRows.size()));
            // v3.10.10.2：图案路径此前 blockRows=1 ⇒ 早停批次=线程数(8) 时产生数千次
            //   建堆/合并（20k² 图案 stop：92 ms → 785 ms）。早停时按 64 行一个单元分批。
            const int64_t blockRows = opt.stopAtTarget ? 64 : 1;
            const int64_t nUnits = (static_cast<int64_t>(azRows.size()) + blockRows - 1) / blockRows;
            int64_t uBegin = 0;
            int64_t evaluatedRows = 0;
            // v3.9.6.1：只有「提前停止」才需要分批（每批一次判停）。否则一次并行跑完，
            //   避免每批新建/合并堆的开销（严格图案匹配 1.5 → 163 ms 的回归就是它造成的）。
            // v3.10.6（用户反馈）：恢复「每批 = 线程数 个行块」的并行度。
            const int64_t batchUnits = opt.stopAtTarget ? static_cast<int64_t>(nw) : nUnits;
            while (uBegin < nUnits && !earlyStop) {
                const int64_t uEnd = (std::min)(nUnits, uBegin + batchUnits);
                std::vector<TopNHeap> heaps;
                heaps.reserve(static_cast<size_t>(nw));
                for (int w = 0; w < nw; ++w) heaps.emplace_back(opt.targetCount);
                std::vector<int64_t> found(static_cast<size_t>(nw), 0);
                std::atomic<int64_t> nextU{ uBegin };
                {
                    std::vector<std::thread> pool;
                    pool.reserve(static_cast<size_t>(nw));
                    for (int w = 0; w < nw; ++w) {
                        pool.emplace_back([&, w]() {
                            TopNHeap& h = heaps[static_cast<size_t>(w)];
                            int64_t f = 0;
                            for (;;) {
                                if (cancel.load(std::memory_order_relaxed)) break;
                                const int64_t u = nextU.fetch_add(1, std::memory_order_relaxed);
                                if (u >= uEnd) break;
                                const int64_t rb = u * blockRows;
                                const int64_t re = (std::min)(static_cast<int64_t>(azRows.size()),
                                                              rb + blockRows);
                                for (int64_t i = rb; i < re; ++i) {
                                    evalRowSel(azRows[static_cast<size_t>(i)], h, f);
                                }
                            }
                            found[static_cast<size_t>(w)] = f;
                        });
                    }
                    for (auto& th : pool) th.join();
                }
                if (cancel.load(std::memory_order_relaxed)) {
                    rowCancelled = true;
                    break;
                }
                for (int w = 0; w < nw; ++w) {
                    totalFound += found[static_cast<size_t>(w)];
                    for (const Scored& s : heaps[static_cast<size_t>(w)].sorted()) heap.push(s);
                }
                const int64_t rowsDone = (std::min)(static_cast<int64_t>(azRows.size()), uEnd * blockRows);
                evaluatedRows = rowsDone;
                globalWinDone = rowsDone * windowsDoneRow;
                reportWin(globalWinDone);
                uBegin = uEnd;
                // 每批结束做一次无损早停判定（与顺序路径同一套下界）
                if (opt.stopAtTarget && heap.full() && uBegin < nUnits) {
                    const double nth = heap.worstDist();
                    double L = std::numeric_limits<double>::infinity();
                    if (!smartOrder) {
                        L = distToRect(sxA, szA, static_cast<double>(d.axMin), static_cast<double>(d.axMax),
                                       static_cast<double>(azRows[static_cast<size_t>(uBegin * blockRows)]),
                                       static_cast<double>(azRows.back()));
                    } else {
                        for (size_t rr = static_cast<size_t>(uBegin * blockRows); rr < azRows.size(); ++rr) {
                            const double dd = std::fabs(static_cast<double>(azRows[rr]) - szA);
                            if (dd < L) L = dd;
                        }
                    }
                    if (nth <= L) earlyStop = true;
                }
            }
            if (cancel.load(std::memory_order_relaxed)) {
                rowCancelled = true;
            } else if (std::getenv("SLIME_DEBUG")) {
                std::fprintf(stderr, "[engine] parallel batched done rows=%lld earlyStop=%d\n",
                             static_cast<long long>(evaluatedRows), earlyStop ? 1 : 0);
                std::fflush(stderr);
            }
        } else {
            for (size_t rowIdx = 0; rowIdx < azRows.size(); ++rowIdx) {
                if (cancel.load(std::memory_order_relaxed)) { rowCancelled = true; break; }
                const int64_t az = azRows[rowIdx];
                evalRowSel(az, heap, totalFound);
                if (cancel.load(std::memory_order_relaxed)) { rowCancelled = true; break; }

                globalWinDone += windowsDoneRow;
                reportWin(globalWinDone);

                // 提前停止判定：剩余窗口不可能优于当前第 N 个。
                // v3.4.8：去掉 dims.size()==1 限制（严格模式四向旋转同样可无损提前停止）
                if (opt.stopAtTarget && heap.full() && !earlyStop) {
                    const double nth = heap.worstDist();
                    double L = std::numeric_limits<double>::infinity();
                    if (rowIdx + 1 < azRows.size()) {
                        if (!smartOrder) {
                            // 光栅：剩余行构成连续矩形
                            L = distToRect(sxA, szA,
                                           static_cast<double>(d.axMin), static_cast<double>(d.axMax),
                                           static_cast<double>(azRows[rowIdx + 1]), static_cast<double>(d.azMax));
                        } else {
                            // 螺旋：剩余行按距起点距离单调不减
                            L = std::fabs(static_cast<double>(azRows[rowIdx + 1]) - szA);
                        }
                    } // 已是最后一行：L = inf，循环自然结束
                    if (nth <= L) earlyStop = true;
                }
                // v3.4.8（用户实测：本选项没有效果）：判定成立就**立刻跳出本变体的行循环**。
                if (earlyStop) break;
            }
        }
        if (rowCancelled) break;

        variantBase += d.nAx * d.nAz;
    }

    out.stats.matchMs = elapsedMs();

    if (cancel.load(std::memory_order_relaxed)) {
        out.cancelled = true;
    } else {
        out.stats.windowsEvaluated = globalWinDone;
        const std::vector<Scored> sorted = heap.sorted();
        out.results.reserve(sorted.size());
        for (const Scored& s : sorted) out.results.push_back(s.m);
        out.stoppedEarly = earlyStop;
        // totalFound：找到的匹配窗口总数；提前停止时精确为堆内 N 个
        out.totalFound = earlyStop ? static_cast<int64_t>(out.results.size()) : totalFound;
    }
    out.stats.totalMs = elapsedMs();
    if (!out.cancelled) {
        matchEm.finish();
        out.ok = true;
    }
}

// ============================ v3.1.1 分块执行（整图/超大区域） ============================
// 位图整幅无法放入内存时：按 z 切成互不重叠的“锚点行组”，每块额外向下多扫
// hMax-1 行（窗口行高），块内调用经典路径（内存 ≤ kChunkWordsLimit），
// 块间并行（≤ kChunkThreads），结果经 (距离, minX, minZ) 归并取全局最近 N。
void SlimeEngine::runChunked(const SearchOptions& opt,
                             const std::atomic<bool>& cancel,
                             const ProgressFn& progress,
                             SearchOutcome& out) const noexcept
{
    using clock = std::chrono::steady_clock;
    const auto t0 = clock::now();
    const auto elapsedMs = [&t0]() {
        return std::chrono::duration<double, std::milli>(clock::now() - t0).count();
    };

    const int64_t x0 = opt.minX, z0 = opt.minZ;
    const int64_t W = static_cast<int64_t>(opt.maxX) - opt.minX + 1;
    const int64_t H = static_cast<int64_t>(opt.maxZ) - opt.minZ + 1;
    const int64_t wpr = (W + 63) / 64;
    const int64_t hMax = std::max<int64_t>(1, windowRowsMax(opt));
    // v3.3.9（任务书 1.1/1.2）：只有「缓存构建模式」收集并写入缓存条目；其他模式一律只读。
    const bool collectCacheChunks = opt.buildMode && opt.cache && opt.cacheWrite;
    out.chunkedPath = true; // v3.3.7.2：供 run() 区分汇总口径
    const int64_t planCap = collectCacheChunks
                                ? std::min<int64_t>(chunkWordsCap(), 2'500'000LL)
                                : chunkWordsCap();
    // v3.4.13（第 3 步）：计划**之前**先估一个并发（perChunkBytes=0 ⇒ 只受线程数与分块并发上限约束），
    //   用它算块数目标；计划定稿后再按真实单块字节数算最终并发（内存预算收紧时以最终值为准）。
    const int concGuess = chunkConcurrencyFor(opt.threads, 0, opt.memBudgetBytes);
    const int64_t targetChunks = chunkTargetFor(collectCacheChunks, concGuess, H, hMax);
    const ChunkPlan plan = chunkPlanFor(H, wpr, hMax, planCap, targetChunks);
    // v3.3.7（任务书 P0-4）：按「单块位图字节数 × 内存预算」决定并发（默认预算 1.5GB）
    const int64_t perChunkBytes = plan.dataRowsCap * wpr * static_cast<int64_t>(sizeof(uint64_t));
    const int conc = chunkConcurrencyFor(opt.threads, perChunkBytes, opt.memBudgetBytes);
    const int64_t totalAnchorRows = std::max<int64_t>(0, H - hMax + 1);
    const int64_t totalEvals = plan.totalDataEvals * W;
    // v3.3.7.2（任务书 1.2）：把引擎口径的总扫描量公开给界面，作为**同源分母**。
    // 分块路径含块间重叠行（每块 hMax-1 行），因此它比「去重区域区块数」略大；
    // 界面若用后者当分母，扫描完成时会算出 >100%。
    if (opt.liveTotal) opt.liveTotal->store(totalEvals, std::memory_order_relaxed);
    // 窗口几何（跨块剪枝用：窗口中心的可达范围）
    const int64_t winW = std::max<int64_t>(1, opt.pattern.cols());
    const int64_t winH = std::max<int64_t>(1, opt.pattern.rows());

    // 块几何
    struct ChunkGeom { int64_t start = 0, rows = 0, winRows = 0; };
    std::vector<ChunkGeom> chunks;
    chunks.reserve(static_cast<size_t>(plan.nChunks));
    {
        int64_t start = 0;
        while (start < H) {
            const int64_t rows = std::min(plan.dataRowsCap, H - start);
            const int64_t winRows = std::max<int64_t>(0, std::min(plan.anchorStep, totalAnchorRows - start));
            chunks.push_back(ChunkGeom{ start, rows, winRows });
            if (rows == plan.dataRowsCap) {
                start += plan.anchorStep;
            } else {
                start = H;
            }
        }
    }
    const int64_t nChunks = static_cast<int64_t>(chunks.size());

    // 全局收集：按 (dist, minX, minZ) 保留最近 N。
    struct BestEntry {
        MatchResult m;
        double dist = 0.0;
    };
    std::vector<BestEntry> best;
    best.reserve(static_cast<size_t>(std::min<int64_t>(opt.targetCount, 1 << 20)));
    const auto better = [](const BestEntry& a, const BestEntry& b) {
        if (a.dist != b.dist) return a.dist < b.dist;
        if (a.m.minX != b.m.minX) return a.m.minX < b.m.minX;
        return a.m.minZ < b.m.minZ;
    };
    std::mutex mu;
    std::atomic<int64_t> totalFound{ 0 };
    std::atomic<int64_t> windowsDone{ 0 };
    std::atomic<bool> anyError{ false };
    // v3.3.7（任务书 P0-1，B 方案）：全局第 N 名距离 + 已剪枝块数（只增不减 → 安全）
    std::atomic<double> globalWorstDist{ std::numeric_limits<double>::infinity() };
    std::atomic<bool> heapFullFlag{ false };
    std::atomic<int64_t> chunksPruned{ 0 };
    // v3.9.10（过程可视化）：跨块汇总 GPU 使用情况（只做展示）
    std::atomic<bool> gpuScanAny{ false };
    std::atomic<bool> gpuMatchAny{ false };
    std::string gpuFallback;
    std::string firstError;
    // v3.3.7.2（任务书步骤 2 / P1-D）：性能状态（块级耗时 / 归并 / 剪枝 / CPU / 内存）
    // 必须声明在 flushCacheBatch 之前（批次回调会累加这几个计数器）。
    slime::perf::CpuSampler perfCpuSampler;
    std::atomic<int64_t> perfMergeTotal{ 0 };
    std::atomic<int64_t> perfPruneTotal{ 0 };
    std::atomic<int64_t> perfPruneDrops{ 0 };
    // v3.3.8（任务 1 / ④′ 修复方案 B）：因「本块 0 新增条目」而跳过覆盖声明的块数
    std::atomic<int64_t> perfHollowSkips{ 0 };
    // v3.3.8（任务 6 / E3）：跨块累加的填充耗时（微秒）
    std::atomic<int64_t> perfFillUs{ 0 };
    std::atomic<int64_t> perfCacheHitPoints{ 0 }; // v3.3.8：因缓存位图省掉的填充点数
    std::atomic<int64_t> perfLastSampleMs{ 0 };
    std::atomic<int64_t> perfCpuCount{ 0 };
    std::atomic<int64_t> perfMergeCalls{ 0 };
    std::atomic<double> perfCpuSum{ 0.0 };
    std::atomic<double> perfPeakMB{ 0.0 };
    std::atomic<double> perfPeakSeen{ 0.0 };
    std::atomic<int64_t> perfLockWaitMax{ 0 };
    std::atomic<int64_t> perfCacheWaitMax{ 0 };
    const int64_t perfStartMs = static_cast<int64_t>(elapsedMs());
    slime::IncidentLog::note("search.begin 分块路径 chunks=" + std::to_string(plan.nChunks) +
                             " rows/块=" + std::to_string(plan.dataRowsCap) + " conc=" +
                             std::to_string(conc) + " totalEvals=" + std::to_string(totalEvals) +
                             " cacheWrite=" + std::to_string(collectCacheChunks ? 1 : 0) +
                             (plan.nChunks <= 1
                                  ? " 注意=仅1块→块内多线程补齐（宽扁范围，见 F-4）"
                                  : (plan.nChunks < conc ? " 注意=块数少于并发，部分线程空闲" : "")));
    // 容量预算：未显式给定时按 1GB 兜底（防止大范围搜索缓存无限膨胀）
    // v3.3.7（P0-4）：缓存改为逐块即时归并（见 runChunkBody），不再保留分块片段，
    // 因此没有 cachePieces / piecesEntries 这类随范围增长的容器。
    // v3.3.8（任务 4）：缓存优先排序的可用性（与 useCache 同源；此处只用于「块分类」）
    const bool useCacheForOrder = (opt.cache != nullptr);
    const int64_t cacheBudget = (opt.cacheBudgetBytes > 0)
                                    ? opt.cacheBudgetBytes
                                    : (collectCacheChunks ? int64_t{ 1 } << 30 : 0);

    // v3.3.7.2（任务书步骤 3 / P0-C）：缓存**摊还归并 + 低水位剪枝**。
    // 旧实现每块完成就 mergeRegion 一次（O(N) 全表重建，全程持全局锁 mu）——
    // 开缓存时分块上限被压到 2.5M words ⇒ 439 亿场景有 277 块 ⇒ 277 次全表重建，
    // 实测 1.2 亿条目时单次 181~718 ms ⇒ 串行合并开销上百秒，且 11 个线程阻塞在同一把锁上。
    // 新策略：
    //   * 增量先攒进「批次」（条目数或块数达阈值才真正归并），一次 mergeRaw 合并多个区域；
    //   * 归并用**独立的 cacheMu**，不再占用 mu（mu 只保护 best/计数等共享状态）；
    //   * 剪枝只在批次边界执行，且剪到**低水位**（预算的 90%），避免临界区反复触发。
    // v3.4.13（任务书第 2 步）：单批上限从 16M 降到 4M —— 批越小，单次归并的临界区越短；
    //   配合下面的专职归并线程，工作线程不再为归并排队（实测单次归并降到 ~0.1 s 量级）。
    constexpr int64_t kCacheBatchEntries = 4'000'000; // 单批条目上限（≈32MB）
    constexpr int64_t kCacheBatchChunks = 4;           // 单批块数上限
    constexpr double kCacheLowWater = 0.90;            // 剪枝目标 = 预算 × 0.90
    std::mutex cacheMu;
    std::vector<Rect> pendingRanges;
    std::vector<std::pair<int, int>> pendingEntries;
    int64_t pendingChunks = 0;
    // ---------------- v3.4.13（任务书第 2 步）：归并与扫描解耦 ----------------
    // 旧实现：工作线程在 cacheMu 下直接 mergeRaw（O(N) 位图写入 + 可能的 pruneToFit），
    //   439 亿场景实测单次 1.1~1.8 s；块数一多（第 3 步 2→48）就会变成「扫描线程排队等归并」，
    //   收益被吃光甚至负收益（任务书第四节明确警告的连锁反应）。
    // 现在：工作线程只把本块增量**移入**批次并入队（短锁 µs 级）后立刻继续扫描；
    //   专职归并线程串行写缓存 —— 写入者仍然唯一 ⇒ CacheManager 无需内部加锁、缓存格式与
    //   最终位图逐位不变（归并顺序只影响「先写哪一位」，置位是幂等的 OR）。
    struct MergeBatch {
        std::vector<Rect> ranges;
        std::vector<std::pair<int, int>> entries;
        int64_t chunks = 0;
        int64_t ci = -1;
        int64_t enqueueMs = 0;
    };
    const bool mergeInline = []() {
        const char* v = std::getenv("SLIME_MERGE_INLINE");
        return v && *v == '1';
    }();
    std::mutex qMu;
    std::condition_variable qCv;     // 生产者在队列过深时等待（背压）
    std::condition_variable mergeCv; // 归并线程等待新批次 / 退出
    std::deque<MergeBatch> mergeQ;
    int64_t queuedEntries = 0; // qMu 保护
    bool mergeQuit = false;    // qMu 保护：工作线程全部结束
    std::atomic<int64_t> mergeQueueWaitMsMax{ 0 }; // 背压等待最长时间（诊断）
    // v3.3.7.2（任务书步骤 3 / P0-C）：缓存写入**准入控制**状态。
    // 判据：预算能容纳的条目数 = cacheBudgetBytes / 8（每条目 8 字节）。
    // 分块路径每块收集到的条目数可观测：一旦累计超过「可容纳条目」，继续收集只是
    // 白做工（收集→排序→合并→立刻被剪枝丢弃）。439.8 亿 + 密度 0.75 实测每块约 1600 万条，
    // 全范围 277 块共约 44 亿条（≈35GB），而 1GiB 预算只放得下 1.34 亿条 ⇒ 97% 被立即丢弃。
    const int64_t cacheCapacityEntries = (cacheBudget > 0) ? (cacheBudget / 8) : 0;
    std::atomic<int64_t> collectedEntries{ 0 };
    std::atomic<bool> cacheAdmissionClosed{ false };
    // v3.3.9（任务书 1.1）：构建模式达到容量上限 / 已跳过（缓存已覆盖）区块数
    std::atomic<bool> budgetStop{ false };
    std::atomic<int64_t> buildSkipped{ 0 };
    const auto closeCacheAdmission = [&](int64_t ci, int64_t collected) {
        if (cacheAdmissionClosed.exchange(true)) return;
        slime::IncidentLog::note("cache.admit 关闭缓存写入：块 " + std::to_string(ci) + " 已收集 " +
                                 std::to_string(collected) + " 条目 > 预算可容纳 " +
                                 std::to_string(cacheCapacityEntries) +
                                 "（继续收集会被立即剪枝丢弃，纯浪费；已合并的范围仍然有效）");
    };
    // v3.4.13（第 2 步）：真正写缓存的动作（**调用者必须持有 cacheMu**）。
    //   同时被「内联路径」（SLIME_MERGE_INLINE=1 / 收尾）与「专职归并线程」调用 ——
    //   两条路都保证同一时刻只有一个写入者。
    const auto applyMergeToCache = [&](std::vector<Rect>& ranges,
                                       std::vector<std::pair<int, int>>& entries, int64_t batched,
                                       int64_t ci, int64_t waitMs) {
        if (!collectCacheChunks || !opt.cacheWrite) return;
        if (ranges.empty() && entries.empty()) return;
        const int64_t entriesBefore = opt.cacheWrite->entryCount();
        const int64_t added = static_cast<int64_t>(entries.size());
        const int64_t tMerge0 = static_cast<int64_t>(elapsedMs());
        opt.cacheWrite->mergeRaw(ranges, entries);
        const int64_t mergeMs = static_cast<int64_t>(elapsedMs()) - tMerge0;
        perfMergeTotal.fetch_add(mergeMs, std::memory_order_relaxed);
        perfMergeCalls.fetch_add(1, std::memory_order_relaxed);
        slime::perf::chunkMerge(ci, waitMs, mergeMs, entriesBefore, added, batched);
        ranges.clear();
        entries.clear();
        if (cacheBudget > 0 && opt.cacheWrite->sizeBytes() > cacheBudget) {
            if (opt.buildMode) {
                // v3.3.9（任务书 1.1）：构建模式的第二个完成条件 —— **达到缓存容量上限即停止**。
                // 这里不做「边写边丢最旧」的剪枝：那会让构建永远到不了范围终点（半途而废）。
                budgetStop.store(true, std::memory_order_relaxed);
                return;
            }
            const int64_t soft = static_cast<int64_t>(static_cast<double>(cacheBudget) * kCacheLowWater);
            const size_t rangesBefore = opt.cacheWrite->ranges().size();
            const int64_t tPrune0 = static_cast<int64_t>(elapsedMs());
            opt.cacheWrite->pruneToFit(soft);
            const int64_t pruneMs = static_cast<int64_t>(elapsedMs()) - tPrune0;
            const int64_t drops = static_cast<int64_t>(rangesBefore) -
                                  static_cast<int64_t>(opt.cacheWrite->ranges().size());
            if (drops > 0 || pruneMs > 20) {
                perfPruneTotal.fetch_add(pruneMs, std::memory_order_relaxed);
                perfPruneDrops.fetch_add(drops, std::memory_order_relaxed);
                slime::perf::cachePrune(ci, pruneMs, drops, opt.cacheWrite->entryCount(),
                                        opt.cacheWrite->sizeBytes());
            }
        }
    };

    // v3.4.13（第 2 步）：旧的内联归并入口（**调用者必须持有 cacheMu**）。
    //   仅在 SLIME_MERGE_INLINE=1（A/B 对照 / 回滚）与收尾强制冲刷时使用。
    const auto flushCacheBatch = [&](int64_t ci, bool force) {
        if (!collectCacheChunks || !opt.cacheWrite) return;
        if (pendingRanges.empty() && pendingEntries.empty()) return;
        if (!force && static_cast<int64_t>(pendingEntries.size()) < kCacheBatchEntries &&
            pendingChunks < kCacheBatchChunks) {
            return;
        }
        const int64_t batched = pendingChunks;
        pendingChunks = 0;
        applyMergeToCache(pendingRanges, pendingEntries, batched, ci, 0);
    };
    // v3.4.13（第 2 步）：工作线程把本块增量**移入**队列（短锁）后立刻返回扫描。
    //   背压：队列内条目超过 2 批上限时等待归并线程消费（内存有界，不会因归并跟不上而爆）。
    const auto enqueueMerge = [&](MergeBatch&& b, int64_t ci) {
        const int64_t tEnq = static_cast<int64_t>(elapsedMs());
        b.ci = ci;
        b.enqueueMs = tEnq;
        std::unique_lock<std::mutex> ql(qMu);
        while (queuedEntries > kCacheBatchEntries * 2 && !mergeQuit) {
            qCv.wait_for(ql, std::chrono::milliseconds(20));
        }
        const int64_t waited = static_cast<int64_t>(elapsedMs()) - tEnq;
        if (waited > mergeQueueWaitMsMax.load(std::memory_order_relaxed)) {
            mergeQueueWaitMsMax.store(waited, std::memory_order_relaxed);
        }
        queuedEntries += static_cast<int64_t>(b.entries.size());
        mergeQ.push_back(std::move(b));
        ql.unlock();
        mergeCv.notify_one();
    };
    // v3.4.13（第 2 步）：专职归并线程 —— 唯一的缓存写入者（因而 CacheManager 无需内部加锁）。
    const auto mergerBody = [&]() {
        for (;;) {
            MergeBatch b;
            {
                std::unique_lock<std::mutex> ql(qMu);
                mergeCv.wait(ql, [&]() { return !mergeQ.empty() || mergeQuit; });
                if (mergeQ.empty()) {
                    if (mergeQuit) break;
                    continue;
                }
                b = std::move(mergeQ.front());
                mergeQ.pop_front();
                queuedEntries -= static_cast<int64_t>(b.entries.size());
                ql.unlock();
                qCv.notify_all(); // 生产者可以继续入队
            }
            const int64_t waitMs = static_cast<int64_t>(elapsedMs()) - b.enqueueMs;
            std::lock_guard<std::mutex> cacheLock(cacheMu); // 与内联路径互斥（同一时刻唯一写入者）
            applyMergeToCache(b.ranges, b.entries, b.chunks > 0 ? b.chunks : 1, b.ci, waitMs);
        }
    };

    // 与经典路径 TopNHeap 相同的方向：better 作为堆比较子 → 堆顶为当前最差
    const auto pushBest = [&](const BestEntry& e) {
        const int64_t cap = opt.targetCount;
        if (static_cast<int64_t>(best.size()) < cap) {
            best.push_back(e);
            std::push_heap(best.begin(), best.end(), better);
        } else if (better(e, best.front())) {
            std::pop_heap(best.begin(), best.end(), better);
            best.back() = e;
            std::push_heap(best.begin(), best.end(), better);
        }
    };

    // 进度：分块粒度（每完成一块汇报一次，整块扫描+匹配合计）
    std::atomic<int64_t> chunksDone{ 0 };

    // v3.3.7（任务书 P0-1，B 方案）：跨块剪枝判定 —— 本块是否存在「可能进入全局前 N」的窗口。
    // 判定依据：窗口中心距离（与引擎距离口径一致）；与当前第 N 名距离比较。
    // v3.4.11（用户拍板：等距也剪，与经典路径的 `nth <= L` 统一）：判据用 `>= worst`。
    //   无损性：TopN 堆的比较器是 (dist, rank) 字典序（rank = 扫描顺序索引，见 betterThan），
    //   等距窗口只有在 rank 更小时才可能替换第 N 名；而堆里的第 N 名必然是**更早评估**的窗口
    //   （rank 更小）⇒ 等距新窗口进不了前 N ⇒ 与经典路径语义一致（等距不进入前 N）。
    //   用陈旧的（偏大）第 N 名距离只会少跳，不会误跳。
    const auto chunkCannotImprove = [&](int64_t ci) {
        if (noPruneEnv()) return false; // SLIME_NO_PRUNE=1：仅用于 A/B 对照（关闭跨块剪枝）
        if (!heapFullFlag.load(std::memory_order_relaxed)) return false; // 全局堆未满：不剪枝
        const double worst = globalWorstDist.load(std::memory_order_relaxed);
        if (!(worst < std::numeric_limits<double>::infinity())) return false;
        const ChunkGeom& ch = chunks[static_cast<size_t>(ci)];
        if (ch.winRows <= 0) return true; // 该块没有需要评估的锚点行
        const double cxLo = static_cast<double>(x0) + (winW - 1) / 2.0;
        const double cxHi = static_cast<double>(x0 + W - winW) + (winW - 1) / 2.0;
        const double czLo = static_cast<double>(z0 + ch.start) + (winH - 1) / 2.0;
        const double czHi = static_cast<double>(z0 + ch.start + ch.winRows - 1) + (winH - 1) / 2.0;
        if (cxHi < cxLo || czHi < czLo) return true;
        return distToRect(static_cast<double>(opt.startX), static_cast<double>(opt.startZ),
                          cxLo, cxHi, czLo, czHi) >= worst;
    };

    // v3.3.9.1（任务书 1.2 根因修复）：**在启动工作线程之前**串行预计算「整块已被缓存覆盖」标志。
    // 旧实现让每个工作线程各自调用 opt.cache->covers() / 位图直取 / isSlime()，而同一时刻别的线程
    // 正在 mergeRaw 改写 ranges/bitmaps（CacheManager 无内部锁）⇒ 数据竞争 ⇒ 偶发闪退；开启详细日志
    // 后时序变化、命中概率下降，正是用户描述的「开日志就不崩」。预计算后工作线程不再并发读缓存对象。
    std::vector<uint8_t> chunkCoveredFlags(static_cast<size_t>(nChunks), 0);
    if (opt.cache != nullptr) {
        for (int64_t ci = 0; ci < nChunks; ++ci) {
            const ChunkGeom& cg = chunks[static_cast<size_t>(ci)];
            // 判定域 = 本块**锚点行域**（构建模式登记覆盖声明时用的正是这个域）⇒ 单块范围也能正确判「已覆盖」。
            // 尾部多出的 hMax-1 行属块间重叠行，本来就由下一块覆盖，不参与判定。
            const int64_t anchorRows = (plan.anchorStep > 0 && totalAnchorRows > cg.start)
                                           ? std::min<int64_t>(plan.anchorStep, totalAnchorRows - cg.start)
                                           : cg.rows;
            const int64_t lastRow = cg.start + (std::max<int64_t>(1, anchorRows) - 1);
            const Rect coverRect{ static_cast<int>(x0), static_cast<int>(x0 + W - 1),
                                  static_cast<int>(z0 + cg.start),
                                  static_cast<int>(z0 + std::min<int64_t>(lastRow, cg.start + cg.rows - 1)) };
            chunkCoveredFlags[static_cast<size_t>(ci)] = opt.cache->covers(coverRect) ? 1 : 0;
        }
    }

    // v3.1.2 修复：块间并行改用普通线程池（严禁在 OpenMP 并行区内部再调用
    // omp_set_num_threads —— 块内经典路径会设置线程数，嵌套会导致运行时错误/崩溃）。
    const auto runChunkBody = [&](int64_t ci) {
        const ChunkGeom& ch = chunks[static_cast<size_t>(ci)];
        // v3.3.9（任务书 1.1）：缓存构建模式的「中断续传」——整块已被缓存覆盖 ⇒ 直接跳过，
        // 不重复判定（重启后从头跑一次即可自动接着上次的位置继续）。
        if (opt.buildMode && opt.cache != nullptr) {
            if (chunkCoveredFlags[static_cast<size_t>(ci)] != 0) {
                if (opt.livePhase) opt.livePhase->store(1, std::memory_order_relaxed); // 整块来自缓存
                const int64_t skipped = ch.rows * W;
                buildSkipped.fetch_add(skipped, std::memory_order_relaxed);
                if (opt.liveSkippedCovered) {
                    opt.liveSkippedCovered->fetch_add(skipped, std::memory_order_relaxed);
                }
                chunksDone.fetch_add(1, std::memory_order_relaxed);
                return;
            }
        }
        SearchOptions sub = opt;
        sub.minZ = static_cast<int>(z0 + ch.start);
        sub.maxZ = static_cast<int>(z0 + ch.start + ch.rows - 1);
        // 锚点行域 = [start, start+anchorStep-1]（含旋转等更矮变体的尾部不再越块）
        g_anchorMaxAZ = z0 + ch.start + plan.anchorStep - 1;
        sub.smartRange = false;   // 分块路径按光栅顺序（结果与顺序无关，仅影响“智能”早停）
        // v3.3.7（任务书 P0-1，B 方案）：**允许块内几何提前停止**。
        // 块内停止条件（堆满 + 本块剩余区域不可能更近）对全局最近 N 是安全的：
        // 被跳过的窗口距离 ≥ 本块第 N 名 ≥ 全局第 N 名，因此不可能进入全局前 N。
        sub.stopAtTarget = opt.stopAtTarget;
        // v3.3.7.2（任务书步骤 4 / F-4）：**宽扁范围**（行数 ≤ 每块行数上限、但整图位图超过
        // 经典上限）只会切出 1 块 ⇒ 旧实现 `sub.threads = 1` 会让整场搜索**只跑 1 个线程**
        // （界面上的线程数设置形同虚设，也没有任何提示）。此时块内改用多线程补齐并行度：
        // 只有 1 块在跑，不存在嵌套 OpenMP 导致的超订。
        const int hwCores = static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));
        // 只有 1 块时用块内多线程补齐并行度；**不覆盖**用户显式指定的线程数（opt.threads > 0）
        sub.threads = (nChunks <= 1) ? ((opt.threads > 0) ? opt.threads : hwCores) : 1;
        // v3.3.7.2（任务书步骤 3 / P0-C）：准入控制关闭后，后续分块只读缓存、不再收集条目
        sub.cacheWriteDisabled = cacheAdmissionClosed.load(std::memory_order_relaxed);
        // v3.4.13（连锁反应修复）：构建模式 = 唯一「并发写缓存」的场景 ⇒ 把归并锁交给工作线程，
        //   让「缓存命中填充」的读取与归并写入互斥（读取的数据会拷贝出来）。
        sub.cacheReadMu = collectCacheChunks ? &cacheMu : nullptr;
        // v3.4.13：数据域末尾 hMax-1 行属下一块锚点行域 ⇒ 只有**末块**收集它们（避免重复计入）
        {
            const bool lastChunk = (ci + 1 >= nChunks);
            sub.collectSkipZ0 = sub.minZ + static_cast<int>(ch.winRows);
            sub.collectSkipZ1 = lastChunk ? sub.collectSkipZ0 - 1
                                          : sub.minZ + static_cast<int>(ch.rows) - 1;
        }

        // v3.3.7（任务书 P0-3）：块内进度 —— 引擎内部仍按行上报，这里把它换算成
        // 「全局已扫描区块数 / 全局总扫描量」，让进度条与计数连续推进（≤4Hz）。
        const auto lastReport = std::make_shared<std::atomic<int64_t>>(0);
        const bool fullScanCoverage = true; // 引擎按全量扫描口径换算进度
        const ProgressFn subProgress = [&, lastReport](double engFrac, bool scanning, double, double) {
            if (!progress || !opt.liveScanned) return;
            const int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                      clock::now().time_since_epoch())
                                      .count();
            const int64_t prev = lastReport->load(std::memory_order_relaxed);
            if (nowMs - prev < 250) return; // 节流：最多 4 次/秒
            if (!lastReport->compare_exchange_strong(const_cast<int64_t&>(prev), nowMs,
                                                     std::memory_order_relaxed)) {
                return;
            }
            const int64_t scanned = opt.liveScanned->load(std::memory_order_relaxed);
            double frac = engFrac; // 采样模式：沿用引擎自己的块内比例
            if (fullScanCoverage && totalEvals > 0) {
                frac = std::min(0.999, static_cast<double>(scanned) / static_cast<double>(totalEvals));
            }
            const double el = elapsedMs() / 1000.0;
            const double cps = (el > 0.05) ? static_cast<double>(scanned) / el : 0.0;
            const double eta = (cps > 1.0) ? (static_cast<double>(totalEvals) - static_cast<double>(scanned)) / cps
                                           : 0.0;
            progress(frac, scanning, cps, eta);
        };

        SearchOutcome so;
        // v3.3.7.2（任务书步骤 2 / P1-D）：块级性能事件
        const int64_t perfChunk0 = static_cast<int64_t>(elapsedMs());
        slime::perf::chunkBegin(ci, ch.rows, z0 + ch.start, perfChunk0);
        if (std::getenv("SLIME_DEBUG")) {
            std::fprintf(stderr, "[chunk %lld] pre-run rows=%lld\n", static_cast<long long>(ci),
                         static_cast<long long>(ch.rows));
            std::fflush(stderr);
        }
        runImpl(sub, cancel, subProgress, so, false);
        g_anchorMaxAZ = INT64_MAX; // 恢复（本线程）
        // v3.3.8（任务 6 / E3）：跨块累加填充耗时
        perfFillUs.fetch_add(static_cast<int64_t>(so.stats.fillMs * 1000.0), std::memory_order_relaxed);
        perfCacheHitPoints.fetch_add(so.cacheHitPoints, std::memory_order_relaxed);
        slime::perf::chunkEnd(ci, static_cast<int64_t>(elapsedMs()) - perfChunk0,
                              so.stats.scannedChunks, static_cast<int64_t>(so.results.size()),
                              static_cast<int64_t>(elapsedMs()));
        if (std::getenv("SLIME_DEBUG")) {
            std::fprintf(stderr, "[chunk %lld] post-run ok=%d results=%zu newcache=%zu\n",
                         static_cast<long long>(ci), so.ok, so.results.size(), so.newCacheChunks.size());
            std::fflush(stderr);
        }
        if (cancel.load(std::memory_order_relaxed)) return;

        {
            // v3.3.7.2（任务书步骤 2 / P1-D）：记录「等锁时间 / 归并耗时 / 剪枝耗时」
            const int64_t perfLock0 = static_cast<int64_t>(elapsedMs());
            std::unique_lock<std::mutex> lock(mu);
            const int64_t perfLockWait = static_cast<int64_t>(elapsedMs()) - perfLock0;
            if (perfLockWait > perfLockWaitMax.load(std::memory_order_relaxed)) {
                perfLockWaitMax.store(perfLockWait, std::memory_order_relaxed);
            }
            if (so.gpuScanUsed) gpuScanAny.store(true, std::memory_order_relaxed);
            if (so.gpuMatchUsed) gpuMatchAny.store(true, std::memory_order_relaxed);
            if (!so.gpuFallbackReason.empty() && gpuFallback.empty()) gpuFallback = so.gpuFallbackReason;
            if (!so.ok) {
                if (!anyError.load(std::memory_order_relaxed)) {
                    anyError.store(true, std::memory_order_relaxed);
                    firstError = so.error;
                }
                lock.unlock();
                return;
            }
            for (const MatchResult& r : so.results) {
                const double cx = (static_cast<double>(r.minX) + r.maxX) / 2.0;
                const double cz = (static_cast<double>(r.minZ) + r.maxZ) / 2.0;
                const double d = std::hypot(cx - static_cast<double>(opt.startX),
                                           cz - static_cast<double>(opt.startZ));
                pushBest(BestEntry{ r, d });
            }
            totalFound.fetch_add(so.totalFound, std::memory_order_relaxed);
            windowsDone.fetch_add(so.stats.windowsEvaluated, std::memory_order_relaxed);

            // v3.3.7（任务书 P0-1，B 方案）：堆满后维护「全局第 N 名距离」，供跨块剪枝使用。
            // 该值只会随更优结果变小 → 剪枝判定用陈旧值也是保守的（不会误跳）。
            if (static_cast<int64_t>(best.size()) >= opt.targetCount) {
                globalWorstDist.store(best.front().dist, std::memory_order_relaxed);
                heapFullFlag.store(true, std::memory_order_relaxed);
            }

            // v3.3.7.2（任务书步骤 3 / P0-C）：**摊还归并** —— 不再每块做一次 O(N) 全表重建，
            // 而是把增量攒进批次（见 flushCacheBatch），在独立的 cacheMu 下批量合并。
            // v3.3.9.1（任务书 1.2）：用串行预计算的覆盖标志代替工作线程内的 covers()
            //（消除「一个线程读 ranges/bitmaps、另一个线程 mergeRaw 改写」的数据竞争）
            if (collectCacheChunks && opt.cacheWrite &&
                chunkCoveredFlags[static_cast<size_t>(ci)] == 0 &&
                !cacheAdmissionClosed.load(std::memory_order_relaxed)) {
                collectedEntries.fetch_add(static_cast<int64_t>(so.newCacheChunks.size()),
                                           std::memory_order_relaxed);
                if (cacheCapacityEntries > 0 &&
                    collectedEntries.load(std::memory_order_relaxed) > cacheCapacityEntries) {
                    // 已收集的条目已超过预算容量 → 后续分块不再收集（本块仍照常合并）
                    closeCacheAdmission(ci, collectedEntries.load(std::memory_order_relaxed));
                    // v3.4.13：准入关闭本来就是「预算装不下这么多条目」的同义事件（条目 ≈ 预算/8 字节）
                    //   ⇒ 构建模式下同时置 hitCacheBudget，界面才会如实显示「达到容量上限」。
                    //   （块变小后单块位图可能始终小于预算字节数，只靠 sizeBytes() 判定会漏报。）
                    if (opt.buildMode) budgetStop.store(true, std::memory_order_relaxed);
                }
                const int64_t perfCacheLock0 = static_cast<int64_t>(elapsedMs());
                std::unique_lock<std::mutex> cacheLock(cacheMu);
                const int64_t perfCacheWait = static_cast<int64_t>(elapsedMs()) - perfCacheLock0;
                if (perfCacheWait > perfCacheWaitMax.load(std::memory_order_relaxed)) {
                    perfCacheWaitMax.store(perfCacheWait, std::memory_order_relaxed);
                }
                // v3.3.8（任务 1 / ④′ 修复方案 B）：**登记覆盖声明前先确认「有新增条目」**。
                // 旧实现无条件 `pendingRanges.push_back(sub.region())`：一旦 pruneToFit 整 range 丢条目，
                // 之后**跨运行**再次登记同一区域（该块 0 新增条目，因为其行大多已命中缓存）就会留下
                // 「无条目支撑」的空壳声明 ⇒ covers()=true 而 lookup() 恒返回 0（被判为已知非史莱姆）
                // ⇒ 命中区被判非史莱姆：实测漏 34%、0 假阳性。
                // 语义影响：一个块 0 新增条目 ⇒ 其扫描结果已被保留的 range 覆盖（否则 762 行 × 209715 列
                // 在基岩 ~10% 概率下期望约 1600 万条）⇒ 不登记不损失覆盖信息，只可能让未来重扫（正确性优先）。
                // 已知极小概率例外：整块 762×209715 个位置全部非史莱姆（概率 ≈0.9^1.6e8 ≈ 0），可忽略。
                // v3.3.8（候选 ②，用户预判选项）：**登记域 = 本块的锚点行域**（登记域缩到 758），
                // 不再是 `sub.region()` 的完整数据行域（762）。理由与影响：
                //   * 匹配域按 `g_anchorMaxAZ` 限定在锚点行 [start, start+winRows-1]，而数据行域比它多
                //     hMax-1=4 行（用于最后几个锚点行的窗口）；旧实现声明 762 行 ⇒ 相邻块声明**重叠 4 行**
                //     （两块都真的扫过、结论一致，故不是正确性问题，只是口径与去重上的冗余）；
                //   * 缩到锚点行后相邻块声明互不重叠、与匹配域口径一致；代价是重复搜索时每块有
                //     4/762 ≈ 0.5% 的行不再算「已覆盖」（会重算那几行，并因此走一次增量归并去重）；
                //   * 正确性不变：锚点行域内的每个位置都真的被扫过（史莱姆判定完整）。
                const Rect declareRect{ sub.region().minX, sub.region().maxX, sub.minZ,
                                        sub.minZ + static_cast<int>(ch.winRows) - 1 };
                if (!so.newCacheChunks.empty() && declareRect.valid()) {
                    if (mergeInline) {
                        // 旧路径（SLIME_MERGE_INLINE=1）：持有 cacheMu 就地归并
                        pendingRanges.push_back(declareRect); // 声明与条目同步登记（有支撑才声明）
                        pendingEntries.insert(pendingEntries.end(), so.newCacheChunks.begin(),
                                              so.newCacheChunks.end());
                        so.newCacheChunks.clear();
                        ++pendingChunks;
                        flushCacheBatch(ci, false);
                    } else {
                        // v3.4.13（第 2 步）：移入批次并入队（短锁）—— 扫描线程不再等归并
                        MergeBatch b;
                        b.ranges.push_back(declareRect);
                        b.entries.swap(so.newCacheChunks); // 零拷贝移交
                        b.chunks = 1;
                        enqueueMerge(std::move(b), ci);
                    }
                } else {
                    perfHollowSkips.fetch_add(1, std::memory_order_relaxed);
                }
                so.newCacheChunks.shrink_to_fit();
            }
        }
        // v3.3.7.2（任务书步骤 2 / P1-D）：每 5 秒采样一次 CPU 与内存（锁外执行，避免干扰）
        {
            const int64_t el2 = static_cast<int64_t>(elapsedMs());
            const int64_t last = perfLastSampleMs.load(std::memory_order_relaxed);
            if (el2 - last >= 5000 && perfLastSampleMs.compare_exchange_strong(
                                          const_cast<int64_t&>(last), el2, std::memory_order_relaxed)) {
                double cpu = 0.0, cpuAll = 0.0, ws = 0.0;
                if (perfCpuSampler.sample(&cpu, &cpuAll, &ws)) { // v3.4.13：多线程并发调用已加锁
                    perfCpuSum.fetch_add(cpu, std::memory_order_relaxed);
                    perfCpuCount.fetch_add(1, std::memory_order_relaxed);
                    const double peak = slime::IncidentLog::peakWorkingSetMB();
                    atomicMaxDouble(perfPeakMB, ws);
                    if (ws >= perfPeakSeen.load(std::memory_order_relaxed) && ws > 1.0) {
                        perfPeakSeen.store(ws, std::memory_order_relaxed);
                        slime::perf::memPeak(el2, peak, ws);
                    }
                    slime::perf::cpuSample(el2, cpu, ws, peak);
                }
            }
        }
        const int64_t done = chunksDone.fetch_add(1, std::memory_order_relaxed) + 1;
        if (progress) {
            // v3.3.7（任务书 P0-3）：优先用「真实已扫描区块数 / 总扫描量」作为进度，
            // 与界面显示的 N/M 完全同源；无计数器时退回块完成比例。
            double frac = static_cast<double>(done) / static_cast<double>(nChunks);
            if (opt.liveScanned && totalEvals > 0) {
                frac = static_cast<double>(opt.liveScanned->load(std::memory_order_relaxed)) /
                       static_cast<double>(totalEvals);
            }
            double cps = 0.0, eta = 0.0;
            const double el = elapsedMs() / 1000.0;
            if (el > 0.01 && totalEvals > 0) {
                const double doneEvals = frac * static_cast<double>(totalEvals);
                cps = doneEvals / el;
                if (cps > 1.0) eta = (static_cast<double>(totalEvals) - doneEvals) / cps;
            }
            progress(std::min(0.999, frac), true, cps, eta);
        }
    };

    std::atomic<int64_t> nextChunk{ 0 };
    // v3.3.8（任务 4：缓存优先 + 命中即停）：启用「达到目标数量即停止」时，**先处理「锚点行域已被
    // 缓存覆盖」的块**（这些块的填充几乎全部由缓存位图直取，代价极低），让 TopN 堆尽早填满；
    // 堆满后，剩余未覆盖块由既有的跨块剪枝 `chunkCannotImprove` 跳过（距离下界已劣于第 N 名）⇒ 真正「命中即停」。
    // 不启用提前停止时保持原光栅顺序（不做任何行为改变）。
    std::vector<int64_t> chunkOrder;
    chunkOrder.reserve(static_cast<size_t>(nChunks));
    int64_t cacheFirstCount = 0;
    bool cacheFirstReorder = false;
    bool cacheAllCovered = false; // v3.3.9（1.3）：整区被缓存覆盖 ⇒ 堆满即停
    std::atomic<bool> cacheStopFlag{ false }; // v3.3.8.1（任务书 1.1）：缓存内够数即停是否触发
    if (opt.stopAtTarget && useCacheForOrder && opt.cache != nullptr) {
        // v3.3.9（任务书 1.3 根因②）：覆盖率判定改为**按行覆盖率**（缓存 range 的 X 区间并集
        // 覆盖整行即算覆盖），不再要求「单个 range 同时覆盖整宽 + 整段 Z + wpr 完全相同」——
        // 旧判据在真实缓存（多段、宽度不同）下几乎不可能满足 ⇒ 特性永不触发（实测「未生效」）。
        const std::vector<Rect>& crs = opt.cache->ranges();
        std::vector<uint8_t> rowCov(static_cast<size_t>(H), 0);
        {
            std::vector<std::pair<int64_t, int64_t>> spans;
            spans.reserve(crs.size());
            for (int64_t r = 0; r < H; ++r) {
                const int absZ = static_cast<int>(z0 + r);
                spans.clear();
                for (const Rect& rc : crs) {
                    if (absZ < rc.minZ || absZ > rc.maxZ) continue;
                    spans.emplace_back(rc.minX, rc.maxX);
                }
                if (spans.empty()) continue;
                std::sort(spans.begin(), spans.end());
                int64_t cover = x0;
                for (const auto& sp : spans) {
                    if (sp.first > cover) break;                       // 出现空洞
                    cover = std::max(cover, sp.second + 1);
                    if (cover >= x0 + W) break;                        // 整行覆盖
                }
                rowCov[static_cast<size_t>(r)] = (cover >= x0 + W) ? 1 : 0;
            }
        }
        const auto chunkCovered = [&](int64_t ci) -> bool {
            const ChunkGeom& ch = chunks[static_cast<size_t>(ci)];
            if (ch.rows <= 0) return false;
            for (int64_t r = ch.start; r < ch.start + ch.rows; ++r) {
                if (!rowCov[static_cast<size_t>(r)]) return false;
            }
            return true;
        };
        for (int64_t i = 0; i < nChunks; ++i) {
            if (chunkCovered(i)) {
                chunkOrder.push_back(i);
                ++cacheFirstCount;
            }
        }
        if (cacheFirstCount > 0 && cacheFirstCount < nChunks) {
            for (int64_t i = 0; i < nChunks; ++i) {
                if (!chunkCovered(i)) chunkOrder.push_back(i);
            }
            cacheFirstReorder = true;
        } else if (cacheFirstCount >= nChunks && nChunks > 0) {
            // 整区都被缓存覆盖：堆一满即可停（所有数据都来自缓存 ⇒ 无需再扩展扫描）
            for (int64_t i = 0; i < nChunks; ++i) chunkOrder.push_back(i);
            cacheFirstReorder = true;
            cacheAllCovered = true;
        } else {
            chunkOrder.clear();
        }
        if (std::getenv("SLIME_DEBUG") || slime::IncidentLog::verbose()) {
            std::fprintf(stderr,
                         "[engine] cache-first: covered=%lld/%lld reorder=%d (W=%lld H=%lld rowsCov=%lld)\n",
                         static_cast<long long>(cacheFirstCount), static_cast<long long>(nChunks),
                         cacheFirstReorder ? 1 : 0, static_cast<long long>(W), static_cast<long long>(H),
                         static_cast<long long>(std::count(rowCov.begin(), rowCov.end(), uint8_t{ 1 })));
        }
    }
    if (chunkOrder.empty()) {
        for (int64_t i = 0; i < nChunks; ++i) chunkOrder.push_back(i);
    }
    {
        std::vector<std::thread> pool;
        // v3.4.13（第 2 步）：与工作线程池同生命周期启动专职归并线程
        std::thread mergerThread;
        const bool mergerOn = (!mergeInline && collectCacheChunks && opt.cacheWrite != nullptr);
        if (mergerOn) mergerThread = std::thread(mergerBody);
        const int workerCount = static_cast<int>(std::min<int64_t>(conc, nChunks));
        for (int w = 0; w < workerCount; ++w) {
            pool.emplace_back([&]() {
                for (;;) {
                    const int64_t slot = nextChunk.fetch_add(1, std::memory_order_relaxed);
                    if (slot >= nChunks) break;
                    const int64_t ci = chunkOrder[static_cast<size_t>(slot)];
                    if (cancel.load(std::memory_order_relaxed)) break;
                    // v3.13.8: once the build budget is hit, stop scheduling new chunks instead of
                    // scanning to the natural end (the header promises an immediate stop).
                    if (opt.buildMode && budgetStop.load(std::memory_order_relaxed)) {
                        chunksDone.fetch_add(1, std::memory_order_relaxed);
                        continue;
                    }
                    // v3.3.8.1（任务书 1.1：缓存 + 及时反馈联动）：**缓存优先阶段已凑够目标数 ⇒ 立即停**，
                    // 不再扩展扫描未覆盖区（「及时反馈」语义 = 缓存内够数即停；不保证全局最近 N）。
                    // 仅在「存在缓存覆盖块」的排序生效时启用；无缓存时保持 v3.3.7 的无损剪枝行为。
                    // v3.3.9（任务书 1.3）：整区被缓存覆盖时（cacheAllCovered）堆一满即停；
                    // 否则在「缓存覆盖块」处理完之后、堆已满时立即停（不再扩展扫描未覆盖区）。
                    if (opt.stopAtTarget && cacheFirstReorder &&
                        (cacheAllCovered || slot >= cacheFirstCount) &&
                        heapFullFlag.load(std::memory_order_relaxed)) {
                        cacheStopFlag.store(true, std::memory_order_relaxed);
                        chunksPruned.fetch_add(1, std::memory_order_relaxed);
                        const int64_t doneSkip = chunksDone.fetch_add(1, std::memory_order_relaxed) + 1;
                        if (progress) {
                            const double frac = static_cast<double>(doneSkip) / static_cast<double>(nChunks);
                            progress(std::min(0.999, frac), true, 0.0, 0.0);
                        }
                        continue;
                    }
                    // v3.3.7（任务书 P0-1，B 方案）：跨块剪枝 —— 全局堆已满且本块全部窗口
                    // 的可能最近距离都不优于当前第 N 名时，跳过该块（结果仍为全局最近 N）。
                    if (opt.stopAtTarget && chunkCannotImprove(ci)) {
                        chunksPruned.fetch_add(1, std::memory_order_relaxed);
                        const int64_t done = chunksDone.fetch_add(1, std::memory_order_relaxed) + 1;
                        if (progress) {
                            double frac = static_cast<double>(done) / static_cast<double>(nChunks);
                            if (opt.liveScanned && totalEvals > 0) {
                                frac = static_cast<double>(opt.liveScanned->load(std::memory_order_relaxed)) /
                                       static_cast<double>(totalEvals);
                            }
                            progress(std::min(0.999, frac), true, 0.0, 0.0);
                        }
                        continue;
                    }
                    runChunkBody(ci);
                }
            });
        }
        for (auto& th : pool) th.join();
        // v3.4.13（第 2 步）：排空队列后收束归并线程（此时所有工作线程已结束）
        if (mergerOn) {
            {
                std::lock_guard<std::mutex> ql(qMu);
                mergeQuit = true;
            }
            mergeCv.notify_all();
            mergerThread.join();
        }
    }

    // v3.3.7.2（任务书步骤 3 / P0-C）：收尾 —— 把最后一批增量并入缓存（所有工作线程已结束）
    {
        std::lock_guard<std::mutex> cacheLock(cacheMu);
        flushCacheBatch(-1, true);
    }

    if (cancel.load(std::memory_order_relaxed)) {
        out.cancelled = true;
        out.stats.totalMs = elapsedMs();
        return;
    }
    if (anyError.load(std::memory_order_relaxed)) {
        out.error = firstError;
        // v3.19.0：失败时也保留 GPU 使用/失败原因，便于调用方展示（不再静默丢失）。
        out.gpuScanUsed = gpuScanAny.load(std::memory_order_relaxed);
        out.gpuMatchUsed = gpuMatchAny.load(std::memory_order_relaxed);
        out.gpuFallbackReason = gpuFallback;
        out.stats.totalMs = elapsedMs();
        return;
    }

    // v3.3.7（P0-4）：缓存已在各块完成时即时并入 cacheWrite（见 runChunkBody），此处无需再合并。

    std::sort(best.begin(), best.end(), better);
    out.results.reserve(best.size());
    for (const BestEntry& e : best) out.results.push_back(e.m);
    out.totalFound = totalFound.load(std::memory_order_relaxed);
    // v3.3.7（任务书 P0-3）：真实已扫描区块数（与界面显示的 N/M 同源）；
    // 无计数器时退回计划扫描量 totalEvals（旧口径）。
    out.stats.scannedChunks = opt.liveScanned ? opt.liveScanned->load(std::memory_order_relaxed) : totalEvals;
    out.stats.windowsEvaluated = windowsDone.load(std::memory_order_relaxed);
    out.stats.threadsUsed = conc;
    out.stats.totalMs = elapsedMs();
    out.stats.scanMs = elapsedMs(); // 分块路径扫描/匹配交错，合并报告为总耗时
    // v3.3.8（任务 6 / E3）：填充耗时（跨块累加）
    out.stats.fillMs = static_cast<double>(perfFillUs.load(std::memory_order_relaxed)) / 1000.0;
    out.cacheHitPoints = perfCacheHitPoints.load(std::memory_order_relaxed);
    out.cacheFillSkipped = out.cacheHitPoints > 0;
    // v3.3.7（任务书 P0-1，B 方案）：剪枝统计（>0 表示跨块提前停止生效，结果仍为全局最近 N）
    out.cacheFirstOrder = cacheFirstReorder;
    out.cacheFirstChunks = cacheFirstReorder ? cacheFirstCount : 0;
    out.cacheFirstStopped = cacheStopFlag.load(std::memory_order_relaxed);
    out.chunksPruned = chunksPruned.load(std::memory_order_relaxed);
    // v3.4.11（用户拍板）：缓存优先阶段「堆满即停」（cacheFirstStopped）也是一次真正的提前停止
    // ——旧代码只认 chunksPruned，导致这种情形界面不显示「[提前停止]」（实测：评估窗口从 15.7 万降到
    // 7.9 万却不报提前停止）。
    out.stoppedEarly = (out.chunksPruned > 0) || out.cacheFirstStopped;
    out.gpuScanUsed = gpuScanAny.load(std::memory_order_relaxed);
    out.gpuMatchUsed = gpuMatchAny.load(std::memory_order_relaxed);
    out.gpuFallbackReason = gpuFallback;
    if (std::getenv("SLIME_DEBUG")) {
        std::fprintf(stderr,
                     "[engine] chunked done: chunks=%lld pruned=%lld conc=%d scanned=%lld/%lld results=%zu ms=%.0f\n",
                     static_cast<long long>(nChunks), static_cast<long long>(out.chunksPruned), conc,
                     static_cast<long long>(out.stats.scannedChunks), static_cast<long long>(totalEvals),
                     out.results.size(), out.stats.totalMs);
        std::fflush(stderr);
    }
    // 分块路径的缓存已按块并入 cacheWrite：GUI 不再整区合并（避免整体覆盖声明失真）
    out.cacheHandledIncrementally = collectCacheChunks && (opt.cache != nullptr);
    // v3.3.9（任务书 1.1）：构建模式的收尾统计（是否因容量上限停止 / 已跳过多少已覆盖区块）
    out.hitCacheBudget = budgetStop.load(std::memory_order_relaxed);
    out.buildSkippedChunks = buildSkipped.load(std::memory_order_relaxed);
    // v3.3.7.2（任务书步骤 2 / P1-D）：search.summary —— 各段累计耗时与峰值，供慢搜索归因
    {
        const int64_t mergeTotal = perfMergeTotal.load(std::memory_order_relaxed);
        const int64_t pruneTotal = perfPruneTotal.load(std::memory_order_relaxed);
        const int64_t drops = perfPruneDrops.load(std::memory_order_relaxed);
        const int64_t cpuN = perfCpuCount.load(std::memory_order_relaxed);
        const double cpuAvg = (cpuN > 0) ? perfCpuSum.load(std::memory_order_relaxed) / static_cast<double>(cpuN)
                                         : 0.0;
        const double peakMB = perfPeakMB.load(std::memory_order_relaxed);
        char buf[512];
        std::snprintf(buf, sizeof(buf),
                      "chunks=%lld pruned=%lld scanned=%lld/%lld results=%zu total=%.0fms merge=%lldms "
                      "mergeCalls=%lld prune=%lldms drops=%lld lockWaitMax=%lldms cacheLockWaitMax=%lldms "
                      "cpuAvg=%.1f%% wsPeak=%.0fMB "
                      "conc=%d cacheWrite=%d hollowSkips=%lld fill=%.0fms rowsPerChunk=%lld cacheHitPoints=%lld cacheFirst=%d/%lld cacheStop=%d mergeQueueWaitMax=%lldms mergeMode=%s",
                      static_cast<long long>(nChunks), static_cast<long long>(out.chunksPruned),
                      static_cast<long long>(out.stats.scannedChunks), static_cast<long long>(totalEvals),
                      out.results.size(), out.stats.totalMs, static_cast<long long>(mergeTotal),
                      static_cast<long long>(perfMergeCalls.load(std::memory_order_relaxed)),
                      static_cast<long long>(pruneTotal), static_cast<long long>(drops),
                      static_cast<long long>(perfLockWaitMax.load(std::memory_order_relaxed)),
                      static_cast<long long>(perfCacheWaitMax.load(std::memory_order_relaxed)), cpuAvg, peakMB,
                      conc, collectCacheChunks ? 1 : 0,
                      static_cast<long long>(perfHollowSkips.load(std::memory_order_relaxed)),
                      out.stats.fillMs,
                      static_cast<long long>(plan.dataRowsCap),
                      // v3.3.8.1：缓存相关统计（此前格式串追加了字段却没补实参 ⇒ C4473 警告 + 读到野值）
                      static_cast<long long>(out.cacheHitPoints), out.cacheFirstOrder ? 1 : 0,
                      static_cast<long long>(out.cacheFirstChunks), out.cacheFirstStopped ? 1 : 0,
                      static_cast<long long>(mergeQueueWaitMsMax.load(std::memory_order_relaxed)),
                      mergeInline ? "inline" : "decoupled");
        slime::perf::searchSummary(buf);
        // v3.3.8（任务 1 / ④′ 修复方案 B）：把「跳过空壳声明」的块数显式记一行，便于事后取证
        if (perfHollowSkips.load(std::memory_order_relaxed) > 0) {
            slime::IncidentLog::note(
                "cache.hollow 跳过覆盖声明 " +
                std::to_string(perfHollowSkips.load(std::memory_order_relaxed)) +
                " 个块（该块 0 新增条目 ⇒ 扫描结果已被保留的 range 覆盖；"
                "旧实现会留下无条目支撑的空壳声明 ⇒ covers()=true 而 lookup() 恒 0 ⇒ 漏史莱姆）");
        }
        if (std::getenv("SLIME_DEBUG")) {
            std::fprintf(stderr, "[engine] %s (perfStart=%.0fms)\n", buf,
                         static_cast<double>(perfStartMs));
            std::fflush(stderr);
        }
    }
    out.ok = true;
    if (progress) progress(1.0, false, 0.0, 0.0);
}

// ============================ v3.14.4 命中量估算 ============================
HitEstimate SlimeEngine::estimateHits(const SearchOptions& opt, int maxSamples) noexcept
{
    HitEstimate est;
    // v3.19.0：严格 GPU 模式不做 CPU 抽样估算（没有对应的 GPU 估算内核）；
    // 返回“不可用”而不是在 GPU 模式下偷偷用 CPU 计算，调用方按未估算处理。
    if (opt.gpuRequired) return est;
    const int64_t W = static_cast<int64_t>(opt.maxX) - opt.minX + 1;
    const int64_t H = static_cast<int64_t>(opt.maxZ) - opt.minZ + 1;
    if (W <= 0 || H <= 0) return est;

    const int64_t winRows = opt.pattern.rows();
    const int64_t winCols = opt.pattern.cols();
    if (winRows <= 0 || winCols <= 0) return est;
    const int64_t candX = W - winCols + 1;
    const int64_t candZ = H - winRows + 1;
    if (candX <= 0 || candZ <= 0) {
        est.ok = true;
        return est;
    }
    const int variants = !opt.directionLocked ? 4 : 1;
    est.candidateWindows = candX * candZ * variants;

    // Keep the estimator cheap even for large patterns: at most ~1M cell tests.
    const int64_t windowCells = winRows * winCols;
    const int maxByCells = static_cast<int>((std::max)(int64_t{ 1 }, int64_t{ 1 } << 20) / windowCells);
    maxSamples = (std::max)(1, (std::min)(maxSamples, maxByCells));
    const int side = std::clamp(static_cast<int>(std::sqrt(static_cast<double>((std::max)(1, maxSamples)))), 1, 16);
    const int nx = static_cast<int>(std::min<int64_t>(candX, side));
    const int nz = static_cast<int>(std::min<int64_t>(candZ, side));
    int64_t sampled = 0;
    int64_t hits = 0;
    for (int iz = 0; iz < nz; ++iz) {
        const int64_t az = candZ <= 1 ? opt.minZ : opt.minZ + (static_cast<int64_t>(iz) * (candZ - 1)) / (nz - 1);
        for (int ix = 0; ix < nx; ++ix) {
            const int64_t ax = candX <= 1 ? opt.minX : opt.minX + (static_cast<int64_t>(ix) * (candX - 1)) / (nx - 1);
            bool hit = true;
            for (int r = 0; r < opt.pattern.rows() && hit; ++r) {
                for (int c = 0; c < opt.pattern.cols(); ++c) {
                    const CellState st = opt.pattern.at(r, c);
                    if (st == CellState::Ignore) continue;
                    const bool slime = isSlimeChunk(opt.version, opt.worldSeed,
                                                   static_cast<int>(ax + c), static_cast<int>(az + r));
                    if ((st == CellState::Green && !slime) || (st == CellState::White && slime)) {
                        hit = false;
                        break;
                    }
                }
            }
            ++sampled;
            if (hit) ++hits;
        }
    }
    est.ok = sampled > 0;
    est.sampledWindows = sampled;
    est.sampleHits = hits;
    est.hitRate = sampled > 0 ? static_cast<double>(hits) / static_cast<double>(sampled) : 0.0;
    if (est.ok) {
        long double e = static_cast<long double>(est.hitRate) * static_cast<long double>(est.candidateWindows);
        est.estimatedHits = static_cast<int64_t>(std::llround(e));
        if (est.sampleHits > 0 && est.estimatedHits < 1) est.estimatedHits = 1;
        if (est.estimatedHits > est.candidateWindows) est.estimatedHits = est.candidateWindows;
    }
    return est;
}

// ============================ v3.1.1 耗时估算 ============================
namespace {

struct TimingCalibration {
    double scanRate = 0.0;    // chunks/s
    double matchRate = 0.0;   // windows/s
    double overheadSec = 0.0;
    double areaSecPerChunk = 0.0; // total wall time / requested area, for stop/smart modes
    int samples = 0;
};

std::mutex g_timingMutex;
std::unordered_map<std::string, TimingCalibration> g_timingCalibration;

std::string makeTimingKey(const SearchOptions& o, int threads, bool gpuScanUsed)
{
    int green = 0, white = 0;
    for (int r = 0; r < o.pattern.rows(); ++r)
        for (int c = 0; c < o.pattern.cols(); ++c) {
            const CellState st = o.pattern.at(r, c);
            if (st == CellState::Green) ++green;
            else if (st == CellState::White) ++white;
        }
    std::ostringstream s;
    s << static_cast<int>(o.version) << '|'
      << o.pattern.rows() << 'x' << o.pattern.cols() << ':' << green << ',' << white << '|'
      << (o.directionLocked ? 1 : 0) << (o.stopAtTarget ? 1 : 0) << (o.smartRange ? 1 : 0)
      << (o.useCache ? 1 : 0)
      << (o.gpuScan ? 1 : 0) << (gpuScanUsed ? 1 : 0) << (o.buildMode ? 1 : 0) << '|'
      << threads << '|' << o.targetCount;
    return s.str();
}

void rememberTiming(const std::string& key, const TimingCalibration& value)
{
    std::lock_guard<std::mutex> lk(g_timingMutex);
    auto& slot = g_timingCalibration[key];
    if (slot.samples == 0) {
        slot = value;
    } else {
        const double a = 0.35;
        slot.scanRate = slot.scanRate * (1.0 - a) + value.scanRate * a;
        slot.matchRate = slot.matchRate * (1.0 - a) + value.matchRate * a;
        slot.overheadSec = slot.overheadSec * (1.0 - a) + value.overheadSec * a;
        slot.areaSecPerChunk = slot.areaSecPerChunk * (1.0 - a) + value.areaSecPerChunk * a;
        slot.samples += value.samples;
    }
}

bool lookupTiming(const std::string& key, TimingCalibration& out)
{
    std::lock_guard<std::mutex> lk(g_timingMutex);
    const auto it = g_timingCalibration.find(key);
    if (it == g_timingCalibration.end() || it->second.samples <= 0) return false;
    out = it->second;
    return true;
}

} // namespace

void SlimeEngine::recordActualTiming(const SearchOptions& options, const SearchStats& stats,
                                     bool gpuScanUsed) noexcept
{
    // 构建模式不是普通搜索；记录实际是否走了 GPU（不是只看开关是否打开）。
    if (options.buildMode) return;
    if (stats.scanMs <= 0.0 || stats.scannedChunks <= 0) return;

    TimingCalibration v;
    v.scanRate = static_cast<double>(stats.scannedChunks) / (stats.scanMs / 1000.0);
    v.matchRate = stats.matchMs > 0.0 && stats.windowsEvaluated > 0
                      ? static_cast<double>(stats.windowsEvaluated) / (stats.matchMs / 1000.0)
                      : 0.0;
    v.overheadSec = (std::max)(0.0, (stats.totalMs - stats.scanMs - stats.matchMs) / 1000.0);
    const int64_t W = static_cast<int64_t>(options.maxX) - options.minX + 1;
    const int64_t H = static_cast<int64_t>(options.maxZ) - options.minZ + 1;
    if (W > 0 && H > 0 && stats.totalMs > 0.0)
        v.areaSecPerChunk = (stats.totalMs / 1000.0) / static_cast<double>(W * H);
    v.samples = 1;
    const int threads = options.threads > 0 ? options.threads : 0;
    rememberTiming(makeTimingKey(options, threads, gpuScanUsed), v);
}

std::string SlimeEngine::timingFeatureKey(const SearchOptions& options, int threads, bool gpuScanUsed)
{
    return makeTimingKey(options, threads, gpuScanUsed);
}

std::string SlimeEngine::exportTimingCalibration()
{
    std::lock_guard<std::mutex> lk(g_timingMutex);
    std::ostringstream out;
    out << std::setprecision(12);
    for (const auto& [key, v] : g_timingCalibration) {
        out << key << '\t' << v.scanRate << '\t' << v.matchRate << '\t'
            << v.overheadSec << '\t' << v.areaSecPerChunk << '\t' << v.samples << '\n';
    }
    return out.str();
}

void SlimeEngine::importTimingCalibration(const std::string& text)
{
    std::lock_guard<std::mutex> lk(g_timingMutex);
    std::istringstream in(text);
    std::string line;
    int loaded = 0;
    while (std::getline(in, line) && loaded < 256) {
        std::istringstream row(line);
        std::string key;
        TimingCalibration v;
        if (!std::getline(row, key, '\t')) continue;
        if (!(row >> v.scanRate)) continue;
        row >> v.matchRate >> v.overheadSec >> v.areaSecPerChunk >> v.samples;
        if (!key.empty() && v.samples > 0) {
            g_timingCalibration[key] = v;
            ++loaded;
        }
    }
}

bool SlimeEngine::estimateSearch(const SearchOptions& opt, int threads, SearchEstimate& est) noexcept
{
    est = SearchEstimate();
    const int64_t W = static_cast<int64_t>(opt.maxX) - opt.minX + 1;
    const int64_t H = static_cast<int64_t>(opt.maxZ) - opt.minZ + 1;
    const int64_t wpr = (W + 63) / 64;
    const int64_t hMax = std::max<int64_t>(1, windowRowsMax(opt));
    if (W <= 0 || H <= 0) return false;

    // 样本区域（小块实测速率：扫描按当前判定；匹配按当前模式/图案）
    const int64_t sw = std::min<int64_t>(W, 1024);
    const int64_t sh = std::min<int64_t>(H, 1024);
    const int64_t needW = opt.pattern.cols();
    const int64_t needH = opt.pattern.rows();
    if (sw < needW || sh < needH) return false; // 样本不足以评估匹配速率

    SearchOptions sample = opt;
    sample.smartRange = false;
    sample.stopAtTarget = false;
    sample.threads = 1; // 匹配本身单线程；分块内扫描亦单线程 → 用单线程速率推算

    // v3.15.x：三个空间样本（左上/中心/右下），避免只测 minX/minZ 角落。
    //   不同群系/cache/密度下速度可能差数倍，单点外推是旧估算严重偏差的来源之一。
    const int64_t midX = opt.minX + (W - sw) / 2;
    const int64_t midZ = opt.minZ + (H - sh) / 2;
    const int64_t endX = opt.maxX - sw + 1;
    const int64_t endZ = opt.maxZ - sh + 1;
    const std::pair<int64_t, int64_t> origins[3] = {
        { opt.minX, opt.minZ }, { midX, midZ }, { endX, endZ }
    };
    std::vector<double> scanRates;
    std::vector<double> matchRates;
    int usedSamples = 0;
    SlimeEngine engine;
    for (int si = 0; si < 3; ++si) {
        bool duplicate = false;
        for (int sj = 0; sj < si; ++sj)
            if (origins[si] == origins[sj]) { duplicate = true; break; }
        if (duplicate) continue;
        sample.minX = static_cast<int>(origins[si].first);
        sample.minZ = static_cast<int>(origins[si].second);
        sample.maxX = sample.minX + static_cast<int>(sw - 1);
        sample.maxZ = sample.minZ + static_cast<int>(sh - 1);
        SearchOutcome so;
        std::atomic<bool> localCancel{ false };
        engine.runImpl(sample, localCancel, nullptr, so, false);
        if (!so.ok) continue;
        // v3.10.10.1：最小密度=0 走「最近 N 快速路径」时样本耗时可能接近 0（未扫描整图）——
        //   这不代表估算失败；用 0.01 ms 下限避免除零。
        const double sampleScanMs = (std::max)(0.01, so.stats.scanMs);
        const double sampleMatchMs = std::max(0.0, so.stats.totalMs - so.stats.scanMs);
        scanRates.push_back(static_cast<double>(sw * sh) / (sampleScanMs / 1000.0));
        if (sampleMatchMs > 0.0 && so.stats.windowsEvaluated > 0) {
            matchRates.push_back(static_cast<double>(so.stats.windowsEvaluated) /
                                 (sampleMatchMs / 1000.0));
        }
        ++usedSamples;
    }
    if (scanRates.empty()) return false;

    auto median = [](std::vector<double>& values) {
        if (values.empty()) return 0.0;
        const size_t mid = values.size() / 2;
        std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(mid), values.end());
        return values[mid];
    };
    const double scanRate = median(scanRates);
    const double matchRate = matchRates.empty() ? 0.0 : median(matchRates);

    // 提前停止的样本：普通三点样本刻意关掉了 stopAtTarget，会把“只扫一部分”
    // 当成“扫完整图”。再跑一组开启提前停止的样本，用实际扫描面积比例修正。
    double earlyFactor = 1.0;
    if (opt.stopAtTarget) {
        std::vector<double> fractions;
        for (int si = 0; si < 3; ++si) {
            bool duplicate = false;
            for (int sj = 0; sj < si; ++sj)
                if (origins[si] == origins[sj]) { duplicate = true; break; }
            if (duplicate) continue;
            SearchOptions stopSample = opt;
            stopSample.minX = static_cast<int>(origins[si].first);
            stopSample.minZ = static_cast<int>(origins[si].second);
            stopSample.maxX = stopSample.minX + static_cast<int>(sw - 1);
            stopSample.maxZ = stopSample.minZ + static_cast<int>(sh - 1);
            stopSample.threads = 1;
            SearchOutcome so;
            std::atomic<bool> localCancel{ false };
            engine.runImpl(stopSample, localCancel, nullptr, so, false);
            if (so.ok && so.stoppedEarly && so.stats.scannedChunks > 0) {
                fractions.push_back(
                    std::clamp(static_cast<double>(so.stats.scannedChunks) /
                                   static_cast<double>(sw * sh),
                               0.02, 1.0));
            }
        }
        if (!fractions.empty()) earlyFactor = median(fractions);
    }

    est.areaChunks = W * H;
    est.windows = windowsTotalFor(opt, W, H);
    est.scanRate = scanRate;
    est.matchRate = matchRate;
    est.sampleCount = usedSamples;

    const int64_t collectEst = (opt.version == Version::Bedrock) && opt.useCache;
    const int64_t planCap = collectEst ? std::min<int64_t>(chunkWordsCap(), 2'500'000LL)
                                       : chunkWordsCap();
    // v3.4.13（第 3 步）：与 runChunked 用同一套块数目标，否则 ETA 会与实际执行不一致
    const int estConcGuess = chunkConcurrencyFor(threads, 0, opt.memBudgetBytes);
    const int64_t estTarget = chunkTargetFor(collectEst != 0, estConcGuess, H, hMax);
    const ChunkPlan plan = chunkPlanFor(H, wpr, hMax, planCap, estTarget);
    est.chunkRows = static_cast<int>(std::min<int64_t>(plan.dataRowsCap, INT32_MAX));
    est.evalChunks = plan.totalDataEvals * W;
    est.chunkConcurrency = chunkConcurrencyFor(threads, 0, opt.memBudgetBytes);

    const double conc = std::max(1, est.chunkConcurrency);
    est.scanWallSec = est.evalChunks / (est.scanRate * conc);
    if (est.matchRate > 0.0) {
        est.matchWallSec = static_cast<double>(est.windows) / (est.matchRate * conc);
    } else {
        est.matchWallSec = 0.0; // 无窗口可测（例如图案无有效格）：匹配阶段可忽略
    }
    est.totalSec = est.scanWallSec + est.matchWallSec;
    if (earlyFactor < 1.0) {
        est.scanWallSec *= earlyFactor;
        est.matchWallSec *= earlyFactor;
        est.totalSec = est.scanWallSec + est.matchWallSec;
    }
    TimingCalibration calib;
    const int keyThreads = opt.threads > 0 ? opt.threads : 0;
    const bool gpuExpected = opt.gpuScan != nullptr;
    bool haveCalib = lookupTiming(makeTimingKey(opt, keyThreads, gpuExpected), calib);
    if (!haveCalib && gpuExpected)
        haveCalib = lookupTiming(makeTimingKey(opt, keyThreads, false), calib);
    if (haveCalib) {
        if (calib.areaSecPerChunk > 0.0) {
            // 实测总耗时 / 请求面积；同配置重复搜索时比用 evalChunks（含分块重叠）更稳。
            est.totalSec = static_cast<double>(est.areaChunks) * calib.areaSecPerChunk;
            est.matchWallSec = calib.matchRate > 0.0 ? static_cast<double>(est.windows) / calib.matchRate : 0.0;
            est.scanWallSec = (std::max)(0.0, est.totalSec - est.matchWallSec);
        } else {
            est.scanWallSec = calib.scanRate > 0.0 ? static_cast<double>(est.evalChunks) / calib.scanRate : est.scanWallSec;
            est.matchWallSec = calib.matchRate > 0.0 ? static_cast<double>(est.windows) / calib.matchRate : est.matchWallSec;
            est.totalSec = est.scanWallSec + est.matchWallSec + calib.overheadSec;
        }
        est.calibrated = true;
    } else {
        // 首次/新组合的基线修正。三点样本测到的是“热缓存 + 小区域”速率；
        // 全图结果排序、分配、GPU staging 等固定成本没有随样本线性缩放。
        // 系数来自 3.13.12 速度矩阵（4096²/16384²），仅作首轮兜底；
        // 第二次同配置会直接走实测校准。
        double corr = 4.5;
        if (threads == 1) corr = 1.0;
        else if (threads > 1 && threads <= 8) corr = 2.3;
        else if (opt.stopAtTarget) corr = 1.5;
        else corr = 2.6;
        est.scanWallSec *= corr;
        est.matchWallSec *= corr;
        est.totalSec = est.scanWallSec + est.matchWallSec;
    }
    est.ok = est.scanRate > 0.0 && est.totalSec > 0.0;
    return est.ok;
}


// v3.12.3：基岩版缓存分带搜索。
// 每个 band 只加载与该带（含 halo）相交的缓存 pack；band 结束立刻释放 CacheManager，
// 避免把整图位图/条目展开进内存。halo 保证图案/密度窗口跨带时结果不丢失；
// 只收集锚点落在核心 band 内的结果，避免相邻带重复。
void SlimeEngine::runBanded(const SearchOptions& optIn,
                            const std::atomic<bool>& cancel,
                            const ProgressFn& progress,
                            SearchOutcome& out) const noexcept
{
    out = SearchOutcome{};
    if (optIn.gpuRequired) {
        std::string gpuErr;
        if (!strictGpuProviderReady(optIn, gpuErr)) {
            out.error = gpuErr;
            out.gpuFallbackReason = gpuErr;
            return;
        }
    }
    if (!optIn.cacheBandLoader) {
        run(optIn, cancel, progress, out);
        return;
    }
    if (!optIn.region().valid()) {
        out.error = "搜索范围非法";
        return;
    }

    const int bandSize = std::max(16, optIn.cacheBandSize);
    int halo = std::max({ optIn.pattern.rows(), optIn.pattern.cols(), 1 });
    halo = std::max(2, halo + 1); // 安全余量：旋转/窗口边界都覆盖

    const int64_t x0 = optIn.minX, x1 = optIn.maxX;
    const int64_t z0 = optIn.minZ, z1 = optIn.maxZ;
    const int64_t coreW = std::clamp<int64_t>(bandSize, 64, 16384);
    const int64_t nx = std::max<int64_t>(1, (x1 - x0 + coreW) / coreW);
    const int64_t nz = std::max<int64_t>(1, (z1 - z0 + coreW) / coreW);
    const int64_t totalBands = nx * nz;
    // 单带无 halo 仅用于小范围；大范围绝不一次性把整张缓存位图读进内存。
    const int64_t totalChunks = (x1 - x0 + 1) * (z1 - z0 + 1);
    // v3.13.8: the banded path must publish one global denominator; inner runs must not overwrite it.
    if (optIn.liveTotal) optIn.liveTotal->store(totalChunks, std::memory_order_relaxed);
    const bool safeSingleBand = (totalBands == 1) && (totalChunks <= 4LL * 1024 * 1024);

    const auto dist2 = [&](const MatchResult& r) {
        // 与引擎 TopNHeap 同口径：窗口中心的 2×偏移平方距离。
        const int64_t wSize = static_cast<int64_t>(r.maxX) - r.minX + 1;
        const int64_t hSize = static_cast<int64_t>(r.maxZ) - r.minZ + 1;
        const int64_t off2x = static_cast<int64_t>(r.minX) * 2 + (wSize - 1) -
                              2 * static_cast<int64_t>(optIn.startX);
        const int64_t off2z = static_cast<int64_t>(r.minZ) * 2 + (hSize - 1) -
                              2 * static_cast<int64_t>(optIn.startZ);
        return off2x * off2x + off2z * off2z;
    };
    const auto better = [&](const MatchResult& a, const MatchResult& b) {
        const auto da = dist2(a), db = dist2(b);
        if (da != db) return da < db;
        // 与引擎光栅 rank 同口径：X 主序、Z 次序。
        const auto rankOf = [&](const MatchResult& r) {
            const int64_t hSize = static_cast<int64_t>(r.maxZ) - r.minZ + 1;
            const int64_t anchorRows = static_cast<int64_t>(optIn.maxZ) - optIn.minZ + 2 - hSize;
            return static_cast<int64_t>(r.minX - optIn.minX) * anchorRows +
                   static_cast<int64_t>(r.minZ - optIn.minZ);
        };
        const auto ra = rankOf(a), rb = rankOf(b);
        if (ra != rb) return ra < rb;
        return false;
    };

    std::map<std::tuple<int, int, int, int>, MatchResult> merged;
    int64_t scanned = 0;
    int64_t windows = 0;
    int64_t chunksPruned = 0;
    double scanMs = 0, matchMs = 0, totalMs = 0;
    double cacheLoadMs = 0;
    int64_t cacheHitPoints = 0;
    int64_t cacheFirstChunks = 0;
    bool cacheFillSkipped = false;
    bool cacheFirstOrder = false;
    bool cacheFirstStopped = false;
    int64_t gpuRowsResumed = 0;
    bool stoppedEarly = false;
    bool anyOk = false;
    int64_t bandIndex = 0;

    struct BandInfo {
        int64_t cx0 = 0, cx1 = 0, cz0 = 0, cz1 = 0;
        bool cached = false;
        double distance = 0.0;
    };
    std::vector<BandInfo> bands;
    bands.reserve(static_cast<size_t>(totalBands));
    for (int64_t bz = 0; bz < nz; ++bz) {
        for (int64_t bx = 0; bx < nx; ++bx) {
            BandInfo b;
            b.cx0 = x0 + bx * coreW;
            b.cx1 = std::min<int64_t>(x1, b.cx0 + coreW - 1);
            b.cz0 = z0 + bz * coreW;
            b.cz1 = std::min<int64_t>(z1, b.cz0 + coreW - 1);
            if (optIn.cacheBandMayCover) {
                b.cached = optIn.cacheBandMayCover(Rect{ static_cast<int>(b.cx0), static_cast<int>(b.cx1),
                                                          static_cast<int>(b.cz0), static_cast<int>(b.cz1) });
            }
            b.distance = distToRect(static_cast<double>(optIn.startX), static_cast<double>(optIn.startZ),
                                    static_cast<double>(b.cx0), static_cast<double>(b.cx1),
                                    static_cast<double>(b.cz0), static_cast<double>(b.cz1));
            bands.push_back(b);
        }
    }
    // 缓存优先：先处理有缓存的 band，尽早命中并减少无效计算；最终仍按原排序合并结果。
    const bool spatialStop = optIn.stopAtTarget || optIn.smartRange;
    if (spatialStop) {
        std::stable_sort(bands.begin(), bands.end(), [](const BandInfo& a, const BandInfo& b) {
            return a.distance < b.distance;
        });
    } else {
        std::stable_sort(bands.begin(), bands.end(), [](const BandInfo& a, const BandInfo& b) {
            return a.cached && !b.cached;
        });
    }
    for (size_t bandPos = 0; bandPos < bands.size(); ++bandPos) {
        const BandInfo& band = bands[bandPos];
        const int64_t cx0 = band.cx0;
        const int64_t cx1 = band.cx1;
        const int64_t cz0 = band.cz0;
        const int64_t cz1 = band.cz1;
        {
            if (cancel.load(std::memory_order_relaxed)) {
                out.cancelled = true;
                out.ok = false;
                return;
            }
            Rect core{ static_cast<int>(cx0), static_cast<int>(cx1),
                       static_cast<int>(cz0), static_cast<int>(cz1) };
            // 单带（完全覆盖的整范围）不需要 halo；halo 只服务多带边界。
            Rect loaded = safeSingleBand
                              ? core
                              : Rect{ static_cast<int>(cx0) - halo, static_cast<int>(cx1) + halo,
                                      static_cast<int>(cz0) - halo, static_cast<int>(cz1) + halo };
            // 不把 halo 扩到用户搜索范围之外：边界 band 没有必要读取范围外缓存，
            // 否则整块覆盖判断失败，会退化为逐 pack 合并，反而拖慢缓存准备。
            loaded.minX = (std::max)(loaded.minX, static_cast<int>(optIn.minX));
            loaded.maxX = (std::min)(loaded.maxX, static_cast<int>(optIn.maxX));
            loaded.minZ = (std::max)(loaded.minZ, static_cast<int>(optIn.minZ));
            loaded.maxZ = (std::min)(loaded.maxZ, static_cast<int>(optIn.maxZ));

            const auto cacheT0 = std::chrono::steady_clock::now();
            std::shared_ptr<CacheManager> bandCache = optIn.cacheBandLoader(loaded);
            // 缓存准备（读 pack / 组装整带位图）必须计入用户看到的实际耗时。
            cacheLoadMs += std::chrono::duration<double, std::milli>(
                               std::chrono::steady_clock::now() - cacheT0).count();
            if (!bandCache) bandCache = std::make_shared<CacheManager>();

            SearchOptions bandOpt = optIn;
            bandOpt.cacheBandLoader = nullptr;
            bandOpt.cacheBandMayCover = nullptr;
            bandOpt.cache = bandCache.get();
            bandOpt.cacheWrite = nullptr;
            bandOpt.cacheReadMu = nullptr;
            bandOpt.minX = loaded.minX;
            bandOpt.maxX = loaded.maxX;
            bandOpt.minZ = loaded.minZ;
            bandOpt.maxZ = loaded.maxZ;
            bandOpt.stopAtTarget = false;
            bandOpt.smartRange = false;
            // Outer runBanded owns the global denominator; inner run() must not store per-band totals.
            bandOpt.liveTotal = nullptr;

            const auto bandProgress = [&](double frac, bool scanning, double cps, double eta) {
                if (progress) {
                    const double total = static_cast<double>(totalBands);
                    progress((static_cast<double>(bandIndex) + std::clamp(frac, 0.0, 1.0)) / total,
                             scanning, cps, eta);
                }
            };

            SearchOutcome bo;
            run(bandOpt, cancel, bandProgress, bo);
            if (cancel.load(std::memory_order_relaxed)) {
                out.cancelled = true;
                out.ok = false;
                return;
            }
            if (!bo.ok) {
                out.error = bo.error;
                out.gpuScanUsed = out.gpuScanUsed || bo.gpuScanUsed;
                out.gpuMatchUsed = out.gpuMatchUsed || bo.gpuMatchUsed;
                if (out.gpuFallbackReason.empty()) out.gpuFallbackReason = bo.gpuFallbackReason;
                return;
            }
            anyOk = true;
            // v3.13.8: aggregate GPU/fallback/pruning visibility instead of dropping it.
            out.gpuScanUsed = out.gpuScanUsed || bo.gpuScanUsed;
            out.gpuMatchUsed = out.gpuMatchUsed || bo.gpuMatchUsed;
            out.truncated = out.truncated || bo.truncated;
            if (out.gpuFallbackReason.empty() && !bo.gpuFallbackReason.empty()) {
                out.gpuFallbackReason = bo.gpuFallbackReason;
            }
            out.hitCacheBudget = out.hitCacheBudget || bo.hitCacheBudget;
            scanned += bo.stats.scannedChunks;
            windows += bo.stats.windowsEvaluated;
            chunksPruned += bo.chunksPruned;
            scanMs += bo.stats.scanMs;
            matchMs += bo.stats.matchMs;
            totalMs += bo.stats.totalMs;
            if (bo.stoppedEarly) stoppedEarly = true;
            cacheHitPoints += bo.cacheHitPoints;
            cacheFirstChunks += bo.cacheFirstChunks;
            cacheFillSkipped = cacheFillSkipped || bo.cacheFillSkipped;
            cacheFirstOrder = cacheFirstOrder || bo.cacheFirstOrder;
            cacheFirstStopped = cacheFirstStopped || bo.cacheFirstStopped;
            gpuRowsResumed += bo.gpuRowsResumed;

            for (const auto& r : bo.results) {
                // 只接收锚点位于核心带内的结果；halo 只用于计算，不用于输出。
                // 同时要求窗口完全落在原始搜索范围内，避免 halo 边界产生旧引擎不会返回的结果。
                if (r.minX < optIn.minX || r.maxX > optIn.maxX ||
                    r.minZ < optIn.minZ || r.maxZ > optIn.maxZ) continue;
                if (!core.contains(r.minX, r.minZ)) continue;
                const auto key = std::make_tuple(r.minX, r.maxX, r.minZ, r.maxZ);
                auto it = merged.find(key);
                if (it == merged.end() || better(r, it->second)) merged[key] = r;
            }

            if (optIn.stopAtTarget && spatialStop && optIn.targetCount > 0 &&
                static_cast<int64_t>(merged.size()) >= optIn.targetCount && bandPos + 1 < bands.size()) {
                std::vector<MatchResult> top;
                top.reserve(merged.size());
                for (const auto& kv : merged) top.push_back(kv.second);
                std::sort(top.begin(), top.end(), better);
                top.resize(static_cast<size_t>(optIn.targetCount));
                const double worst = 0.5 * std::sqrt(static_cast<double>(dist2(top.back())));
                const int winMax = (std::max)(optIn.pattern.rows(), optIn.pattern.cols());
                const double margin = winMax * 0.5 + 2.0;
                if (worst + margin <= bands[bandPos + 1].distance) {
                    stoppedEarly = true;
                    break;
                }
            }
        }
        ++bandIndex;
    }

    if (cancel.load(std::memory_order_relaxed)) {
        out.cancelled = true;
        out.ok = false;
        return;
    }
    if (!anyOk) {
        out.error = "缓存分带搜索失败";
        return;
    }

    std::vector<MatchResult> results;
    results.reserve(merged.size());
    for (auto& [key, r] : merged) {
        (void)key;
        results.push_back(r);
    }
    std::sort(results.begin(), results.end(), better);
    if (optIn.targetCount > 0 && static_cast<int64_t>(results.size()) > optIn.targetCount) {
        results.resize(static_cast<size_t>(optIn.targetCount));
    }

    out.ok = true;
    // v3.14.4: totalFound is the unique in-region hit count, before targetCount truncation.
    const int64_t uniqueFound = static_cast<int64_t>(merged.size());
    out.results = std::move(results);
    out.totalFound = uniqueFound;
    out.stoppedEarly = stoppedEarly;
    out.cacheHitPoints = cacheHitPoints;
    out.cacheFillSkipped = cacheFillSkipped;
    out.cacheFirstOrder = cacheFirstOrder;
    out.cacheFirstChunks = cacheFirstChunks;
    out.cacheFirstStopped = cacheFirstStopped;
    out.gpuRowsResumed = gpuRowsResumed;
    out.stats.threadsUsed = optIn.threads;
    out.stats.scannedChunks = scanned;
    out.stats.windowsEvaluated = windows;
    out.stats.scanMs = scanMs;
    out.stats.matchMs = matchMs;
    out.stats.cacheLoadMs = cacheLoadMs;
    out.stats.totalMs = totalMs + cacheLoadMs;
    out.chunksPruned = chunksPruned;
    out.chunkedPath = true;
    if (progress) progress(1.0, false, 0.0, 0.0);
}
} // namespace slime
