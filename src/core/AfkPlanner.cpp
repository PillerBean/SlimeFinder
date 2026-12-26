// v3.5.2（任务 1）：环形覆盖挂机点规划 —— 实现（算法说明见 AfkPlanner.h 头注释）
#include "core/AfkPlanner.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <memory>
#include <random>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <limits>
#if defined(_MSC_VER)
#include <intrin.h>
#endif

#include "core/BiomeMap.h"
#include "core/FastMt.h"

#ifdef _OPENMP
#include <omp.h>
#endif

namespace slime {
namespace {

// v3.16.x CPU：稀疏采样/撒点路径下，把 32 个中心打包成一批，逐核偏移
//   调用 FastMt batch32；等价于逐中心窗口判定，但把 17x17 次短行扫描
//   变成 289 次完整的 32 路 MT19937 批次，减少调用/尾块开销。
inline void scoreBedrockCentersBatch(const std::vector<std::pair<int, int>>& centers, int k,
                                     const int32_t* kern, std::vector<int64_t>& scores)
{
    const int kk = 2 * k + 1;
    const size_t n = centers.size();
    scores.assign(n, 0);
    if (n == 0) return;
#pragma omp parallel for schedule(dynamic, 1)
    for (int64_t base = 0; base < static_cast<int64_t>(n); base += 32) {
        const int count = static_cast<int>((std::min)(static_cast<size_t>(32), n - static_cast<size_t>(base)));
        int32_t cxA[32];
        uint32_t czA[32];
        uint8_t outA[32];
        int64_t acc[32] = {};
        for (int dj = -k; dj <= k; ++dj) {
            const int32_t* __restrict krow = kern + static_cast<size_t>(dj + k) * kk;
            for (int di = -k; di <= k; ++di) {
                const int32_t w = krow[di + k];
                if (!w) continue;
                for (int t = 0; t < count; ++t) {
                    const auto& c = centers[static_cast<size_t>(base) + static_cast<size_t>(t)];
                    cxA[t] = static_cast<int32_t>(c.first + di);
                    czA[t] = static_cast<uint32_t>(static_cast<int32_t>(c.second + dj));
                }
                for (int t = count; t < 32; ++t) {
                    cxA[t] = cxA[count - 1];
                    czA[t] = czA[count - 1];
                }
                fastmt::bedrockSlimeBatch32(cxA, czA, outA);
                for (int t = 0; t < count; ++t) {
                    if (outA[t]) acc[t] += w;
                }
            }
        }
        for (int t = 0; t < count; ++t) scores[static_cast<size_t>(base) + static_cast<size_t>(t)] = acc[t];
    }
}

// v3.5.14：规划器自己的线程数 —— 不再依赖 OpenMP 的 ICV。
//   引擎搜索会调用 omp_set_num_threads()，之后同一线程里所有「匿名并行区」都会沿用那个值；
//   实测自检里跑过一次单线程搜索后，环形搜索的粗扫/精修/抛光会整体退化成单线程（慢 3 倍）。
inline bool slimeProfileEnabled() noexcept
{
    static const bool on = std::getenv("SLIME_PROFILE") != nullptr;
    return on;
}

inline int plannerThreads() noexcept
{
#ifdef _OPENMP
    static const int envThreads = [] {
        if (const char* e = std::getenv("SLIME_PLANNER_THREADS")) {
            const int v = std::atoi(e);
            if (v > 0) return (std::min)(64, v);
        }
        return 0;
    }();
    if (envThreads > 0) return envThreads;
    return (std::max)(1, (std::min)(64, omp_get_num_procs()));
#else
    return 1;
#endif
}

// v3.15.x（flow-ring-cancel2）：统一的取消检查点。
//   只做一次 relaxed 读，可放进每行/每候选/每若干次内层循环；取消语义是「尽快退出」，
//   不要求与工作线程发生 happens-before 同步。所有长循环在返回前都必须经过这里，避免
//   GUI 关闭窗口时 join 挂死。
inline bool cancelRequested(const std::atomic<bool>* cancel) noexcept
{
    return cancel != nullptr && cancel->load(std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------
// v3.19.0（strict-backend）：严格 GPU 契约的公共工具。
//
//   gpuRequired=true 表示调用方已通过 GPU 自检并明确要求“只用 GPU”：
//     * 缺少 GPU 会话 / 会话不可用 / 非物理 GPU 设备 ⇒ 立即失败（写 gpuError）；
//     * annulusCoverage / sampleRingScores 一旦尝试且失败 ⇒ 立即失败，不跑 CPU 版本；
//     * 只有“取消”是语义退出，不记为失败。
//   gpuRequired=false 保留旧行为：GPU 失败时写 stderr 并走 CPU 回退（既有测试/探针依赖）。
// ---------------------------------------------------------------------------
bool strictGpuFail(const AfkPlanOptions& opt, const std::string& reason)
{
    const std::string msg = "严格 GPU 模式：已中止（未回退 CPU）：" + reason;
    if (opt.gpuError) *opt.gpuError = msg;
    if (opt.gpuActivity) opt.gpuActivity->failures.fetch_add(1, std::memory_order_relaxed);
    std::fprintf(stderr, "[环形] %s\n", msg.c_str());
    return false;
}

// 严格模式入口校验：GPU 会话必须存在、可用，且是真实物理 GPU（OpenCL CPU 设备不得冒充）。
bool requireStrictGpuReady(const AfkPlanOptions& opt)
{
    if (!opt.gpuRequired) return true;
    if (opt.gpuScan == nullptr) return strictGpuFail(opt, "未注入 GPU 会话（gpuScan 为空）");
    if (!opt.gpuScan->available()) return strictGpuFail(opt, "GPU 会话不可用");
    if (!opt.gpuScan->isGpuDevice()) return strictGpuFail(opt, "当前 OpenCL 设备不是物理 GPU");
    if (opt.cache != nullptr)
        return strictGpuFail(opt, "严格 GPU 模式不接受 CPU 缓存位图作为判定来源");
    return true;
}

// 作用域内标记“当前正在执行 GPU 内核”（支持嵌套；GUI 面板据 busyDepth 显示实际阶段）。
struct GpuBusyScope {
    AfkGpuActivity* activity = nullptr;
    explicit GpuBusyScope(const AfkPlanOptions& o) : activity(o.gpuActivity)
    {
        if (activity) activity->enterBusy();
    }
    ~GpuBusyScope()
    {
        if (activity) activity->leaveBusy();
    }
    GpuBusyScope(const GpuBusyScope&) = delete;
    GpuBusyScope& operator=(const GpuBusyScope&) = delete;
};

// 一次 GPU 环形覆盖调用（annulusCoverage）。成功/失败都记入 gpuActivity；
// 严格模式失败时由调用方检查 gpuError 并立即 return（本函数不写 gpuError）。
bool gpuAnnulusCoverage(const AfkPlanOptions& opt, const int* pref2d, int w, int h, int originX,
                        int originZ, int step, int nx, int nz, int firstX, int firstZ,
                        int innerRadius, int outerRadius, std::vector<int>& out, std::string* errOut)
{
    if (opt.gpuScan == nullptr) {
        if (errOut) *errOut = "GPU 会话为空";
        if (opt.gpuActivity) opt.gpuActivity->failures.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    slime::AnnulusCoverageRequest req;
    req.pref2d = pref2d;
    req.w = w;
    req.h = h;
    req.originX = originX;
    req.originZ = originZ;
    req.step = step;
    req.nx = nx;
    req.nz = nz;
    req.firstX = firstX;
    req.firstZ = firstZ;
    req.innerRadius = innerRadius;
    req.outerRadius = outerRadius;
    std::string err;
    GpuBusyScope busy(opt);
    bool ok = opt.gpuScan->annulusCoverage(req, out, &err);
    if (ok && out.size() != static_cast<size_t>(nx) * static_cast<size_t>(nz)) {
        ok = false;
        err = "GPU 环形覆盖输出数量不符（期望 " + std::to_string(static_cast<long long>(nx) * nz) +
              "，实际 " + std::to_string(out.size()) + "）";
    }
    if (ok) {
        if (opt.gpuActivity) opt.gpuActivity->recordCoverageOk();
    } else {
        if (opt.gpuActivity) opt.gpuActivity->failures.fetch_add(1, std::memory_order_relaxed);
    }
    if (errOut) *errOut = err;
    return ok;
}

// 权重千分比（1.0 → 1000），全程用整数比较，避免内层循环里成千上万次 lround
constexpr int32_t kWeightScale = 1000;

// v3.15.5（单人农场 CPU 精确性能研究）：64 位尾零计数 —— 占用图按字遍历命中位用。
inline int ctz64(uint64_t v) noexcept
{
#if defined(_MSC_VER)
    unsigned long idx = 0;
    _BitScanForward64(&idx, v);
    return static_cast<int>(idx);
#else
    return __builtin_ctzll(v);
#endif
}

// v3.15.5：粗扫散射的入桶条目 —— 权重与「列/行对齐余数」随条目携带。
//   旧实现把权重存进整幅 wq（ow×oh 个 int16，代价是与占用图同尺寸的分配/清零/随机写读），
//   权重只被「该区块参与散射」用到，随条目携带后 wq 完全删除（值和语义逐位不变）。
//   mx/mz = floorMod(cx-ax0, stride) / floorMod(cz-bz0, stride)（0..stride-1），
//   供散射阶段直接定位对齐偏移，免掉每个入桶条目的取模除法。
struct BucketEntry {
    int32_t cx = 0;
    int32_t cz = 0;
    int16_t wm = 0;   // 权重千分比（0..4000）
    int8_t mx = 0;    // floorMod(cx - ax0, stride)
    int8_t mz = 0;    // floorMod(cz - bz0, stride)
};

// v3.15.5：运行期除数的精确地整除（stride 在一次 plan 内固定）。
//   double 倒数 + 余数修正：|v| ≤ 2^31、stride ≥ 1 时 double 的 53 位尾数足以保证估计值
//   与精确商相差不超过 1，修正循环把结果校正成整数精确值（不是近似）。
struct FastDiv {
    double inv = 1.0;
    int s = 1;
    explicit FastDiv(int stride) noexcept : inv(1.0 / static_cast<double>(stride)), s(stride) {}
    inline int floorDiv(int v) const noexcept
    {
        int q = static_cast<int>(std::floor(static_cast<double>(v) * inv));
        int r = v - q * s;
        while (r < 0) { --q; r += s; }
        while (r >= s) { ++q; r -= s; }
        return q;
    }
    inline int floorMod(int v) const noexcept
    {
        const int q = floorDiv(v);
        return v - q * s;
    }
};

// 方块坐标 → 区块坐标（向下取整，负数正确）
inline int floorDiv16(int v) noexcept
{
    return v >= 0 ? (v >> 4) : -((-v + 15) >> 4);
}

// 数学意义上的非负余数（C++ 的 % 对负数向零取整，不能直接用来判同余）。
//   a 可负、b > 0，返回值 ∈ [0, b)。
inline int floorMod(int a, int b) noexcept
{
    const int m = a % b;
    return m < 0 ? m + b : m;
}

// 区块矩形 → 方块矩形（含边界）
inline void chunkRectToBlocks(const Rect& r, int& bx0, int& bz0, int& bx1, int& bz1) noexcept
{
    bx0 = r.minX * 16;
    bz0 = r.minZ * 16;
    bx1 = (r.maxX + 1) * 16 - 1;
    bz1 = (r.maxZ + 1) * 16 - 1;
}

// 占用图 + 积分图（方块分辨率）
struct Occupancy {
    int x0 = 0, z0 = 0;      // 窗口左上角（方块坐标）
    int w = 0, h = 0;        // 窗口尺寸（方块）
    std::vector<int32_t> sum; // (w+1)*(h+1) 前缀和；sum[(z)*(w+1)+x]

    inline int32_t at(int x, int z) const noexcept
    {
        // 越界按 0 处理（窗口外没有史莱姆信息）
        const int ix = x - x0 + 1;
        const int iz = z - z0 + 1;
        if (ix < 1 || iz < 1 || ix > w || iz > h) return 0;
        return sum[static_cast<size_t>(iz) * (w + 1) + ix];
    }
    // [ax..bx] × [az..bz] 的和（含边界，自动裁剪到窗口）
    inline int64_t rect(int ax, int az, int bx, int bz) const noexcept
    {
        ax = (std::max)(ax, x0);
        bx = (std::min)(bx, x0 + w - 1);
        az = (std::max)(az, z0);
        bz = (std::min)(bz, z0 + h - 1);
        if (ax > bx || az > bz) return 0;
        // 二维前缀和：S(bx,bz) - S(ax-1,bz) - S(bx,az-1) + S(ax-1,az-1)
        const int32_t d = at(bx, bz);
        const int32_t b = at(ax - 1, bz);
        const int32_t c = at(bx, az - 1);
        const int32_t a = at(ax - 1, az - 1);
        return static_cast<int64_t>(d) - b - c + a;
    }
};

// 加权占用（千分比）+ 前缀和
struct Weighted {
    int x0 = 0, z0 = 0, w = 0, h = 0;
    std::vector<int32_t> sum;
    inline int32_t at(int x, int z) const noexcept
    {
        const int ix = x - x0 + 1;
        const int iz = z - z0 + 1;
        if (ix < 1 || iz < 1 || ix > w || iz > h) return 0;
        return sum[static_cast<size_t>(iz) * (w + 1) + ix];
    }
    inline int64_t rect(int ax, int az, int bx, int bz) const noexcept
    {
        ax = (std::max)(ax, x0);
        bx = (std::min)(bx, x0 + w - 1);
        az = (std::max)(az, z0);
        bz = (std::min)(bz, z0 + h - 1);
        if (ax > bx || az > bz) return 0;
        return static_cast<int64_t>(at(bx, bz)) - at(ax - 1, bz) - at(bx, az - 1) + at(ax - 1, az - 1);
    }
};

// 圆内史莱姆格数：逐行用积分图一次求和（r2 = 半径平方，含 d² == r2 的边界）
int64_t discSumR2(const Occupancy& occ, int cx, int cz, int64_t r2) noexcept
{
    int64_t total = 0;
    if (r2 < 0) return 0;
    const int r = static_cast<int>(std::sqrt(static_cast<double>(r2)));
    for (int dz = -r; dz <= r; ++dz) {
        const int64_t rem = r2 - static_cast<int64_t>(dz) * dz;
        if (rem < 0) continue;
        int w = static_cast<int>(std::sqrt(static_cast<double>(rem)));
        // 修正浮点误差：确保 (w+1)² + dz² > r2
        while (static_cast<int64_t>(w + 1) * (w + 1) + static_cast<int64_t>(dz) * dz <= r2) ++w;
        while (w > 0 && static_cast<int64_t>(w) * w + static_cast<int64_t>(dz) * dz > r2) --w;
        total += occ.rect(cx - w, cz + dz, cx + w, cz + dz);
    }
    return total;
}

// v3.5.13：一次行循环同时给出「格数」和「加权格数」—— 精确路径的粗扫/精修本来就两样都要，
//           以前是各自完整跑一遍行循环（窗口 1024 时约 2×1000 次矩形求和），现在合成一遍。
// v3.6.21：磁盘「每行半宽」只依赖半径，预算成表 ——
//   粗扫对 25 万个候选逐个重算 sqrt（每次约 300 行）曾是环形规划的主要开销。
struct DiskRows {
    int r = 0;
    std::vector<int> w;   // w[dz + r] = 该行半宽
    bool valid() const noexcept { return r > 0 && !w.empty(); }
};

DiskRows makeDiskRowsR2(int64_t r2) noexcept
{
    DiskRows d;
    if (r2 < 0) return d;
    const int r = static_cast<int>(std::sqrt(static_cast<double>(r2)));
    d.r = r;
    d.w.assign(static_cast<size_t>(2 * r + 1), 0);
    for (int dz = -r; dz <= r; ++dz) {
        const int64_t rem = r2 - static_cast<int64_t>(dz) * dz;
        if (rem < 0) continue;
        int w = static_cast<int>(std::sqrt(static_cast<double>(rem)));
        while (static_cast<int64_t>(w + 1) * (w + 1) + static_cast<int64_t>(dz) * dz <= r2) ++w;
        while (w > 0 && static_cast<int64_t>(w) * w + static_cast<int64_t>(dz) * dz > r2) --w;
        d.w[static_cast<size_t>(dz + r)] = w;
    }
    return d;
}

void annulusRows(const Occupancy& occ, const Weighted* wt, int cx, int cz, const DiskRows& outerRows,
                 const DiskRows* innerRows, int64_t& blocks, int64_t& wsum) noexcept
{
    blocks = 0;
    wsum = 0;
    const auto pass = [&](const DiskRows& d, int sign) {
        for (int dz = -d.r; dz <= d.r; ++dz) {
            const int w = d.w[static_cast<size_t>(dz + d.r)];
            const int z = cz + dz;
            blocks += sign * occ.rect(cx - w, z, cx + w, z);
            if (wt) wsum += sign * wt->rect(cx - w, z, cx + w, z);
        }
    };
    pass(outerRows, +1);
    if (innerRows && innerRows->valid()) pass(*innerRows, -1);
}

void annulusBoth(const Occupancy& occ, const Weighted* wt, int cx, int cz, int inner, int outer,
                 int64_t& blocks, int64_t& wsum) noexcept
{
    const DiskRows o = makeDiskRowsR2(static_cast<int64_t>(outer) * outer);
    if (inner > 0) {
        const DiskRows in = makeDiskRowsR2(static_cast<int64_t>(inner) * inner - 1);
        annulusRows(occ, wt, cx, cz, o, &in, blocks, wsum);
    } else {
        annulusRows(occ, wt, cx, cz, o, nullptr, blocks, wsum);
    }
}

// 圆内触及的史莱姆区块数 + 这些区块的几何重心（区块中心求平均）
// v3.5.8：区块矩形与环带 [inner, outer] 相交则计数（并累计重心）
int countChunksInAnnulus(int cx, int cz, int inner, int outer, const SlimeChunkPredicate& isSlime,
                         double* gx, double* gz)
{
    int n = 0;
    double sx = 0.0, sz = 0.0;
    const int c0x = floorDiv16(cx - outer) - 1, c1x = floorDiv16(cx + outer) + 1;
    const int c0z = floorDiv16(cz - outer) - 1, c1z = floorDiv16(cz + outer) + 1;
    const double inner2 = static_cast<double>(inner) * inner;
    const double outer2 = static_cast<double>(outer) * outer;
    for (int gz2 = c0z; gz2 <= c1z; ++gz2) {
        for (int gx2 = c0x; gx2 <= c1x; ++gx2) {
            if (!isSlime(gx2, gz2)) continue;
            // 区块矩形 [x0,x1]×[z0,z1] 到中心的最短距离（0 表示中心在矩形内）
            const double x0 = gx2 * 16.0, x1 = x0 + 16.0, z0 = gz2 * 16.0, z1 = z0 + 16.0;
            const double nx = (std::max)(x0, (std::min)(static_cast<double>(cx), x1));
            const double nz = (std::max)(z0, (std::min)(static_cast<double>(cz), z1));
            const double dx = nx - cx, dz = nz - cz;
            const double dmin2 = dx * dx + dz * dz;
            // 矩形最远角距离
            const double fx = (std::abs(x0 - cx) > std::abs(x1 - cx)) ? x0 : x1;
            const double fz = (std::abs(z0 - cz) > std::abs(z1 - cz)) ? z0 : z1;
            const double fdx = fx - cx, fdz = fz - cz;
            const double dmax2 = fdx * fdx + fdz * fdz;
            if (dmin2 <= outer2 && dmax2 >= inner2) {
                ++n;
                sx += gx2 * 16.0 + 8.0;
                sz += gz2 * 16.0 + 8.0;
            }
        }
    }
    if (gx) *gx = (n > 0) ? sx / n : static_cast<double>(cx);
    if (gz) *gz = (n > 0) ? sz / n : static_cast<double>(cz);
    return n;
}

int countChunksInDisc(int cx, int cz, int r, const SlimeChunkPredicate& isSlime,
                      double* outCentroidX = nullptr, double* outCentroidZ = nullptr) noexcept
{
    const int c0x = floorDiv16(cx - r), c1x = floorDiv16(cx + r);
    const int c0z = floorDiv16(cz - r), c1z = floorDiv16(cz + r);
    const int64_t r2 = static_cast<int64_t>(r) * r;
    int n = 0;
    double sx = 0.0, sz = 0.0;
    for (int chz = c0z; chz <= c1z; ++chz) {
        for (int chx = c0x; chx <= c1x; ++chx) {
            if (!isSlime(chx, chz)) continue;
            const int bx0 = chx * 16, bx1 = bx0 + 15;
            const int bz0 = chz * 16, bz1 = bz0 + 15;
            const int dx = (cx < bx0) ? (bx0 - cx) : (cx > bx1 ? cx - bx1 : 0);
            const int dz = (cz < bz0) ? (bz0 - cz) : (cz > bz1 ? cz - bz1 : 0);
            if (static_cast<int64_t>(dx) * dx + static_cast<int64_t>(dz) * dz <= r2) {
                ++n;
                sx += bx0 + 7.5;
                sz += bz0 + 7.5;
            }
        }
    }
    if (outCentroidX) *outCentroidX = n ? sx / n : static_cast<double>(cx);
    if (outCentroidZ) *outCentroidZ = n ? sz / n : static_cast<double>(cz);
    return n;
}

AfkCandidate makeCandidate(int x, int z, int r, int64_t covered, const SlimeChunkPredicate& isSlime,
                          int inner = 0)
{
    AfkCandidate c;
    c.x = x;
    c.z = z;
    c.coveredBlocks = covered;
    double gx = 0.0, gz = 0.0;
    c.coveredChunks = (inner > 0) ? countChunksInAnnulus(x, z, inner, r, isSlime, &gx, &gz)
                                  : countChunksInDisc(x, z, r, isSlime, &gx, &gz);
    c.centroidX = gx;
    c.centroidZ = gz;
    const double ddx = static_cast<double>(x) - gx;
    const double ddz = static_cast<double>(z) - gz;
    c.centerDist = std::sqrt(ddx * ddx + ddz * ddz);
    c.chunkX = floorDiv16(x);
    c.chunkZ = floorDiv16(z);
    c.onChunkCorner = (x % 16 == 0) && (z % 16 == 0);
    // v3.5.8：环带面积 = π(R² − r²)
    const double disc = 3.14159265358979323846 *
                        (static_cast<double>(r) * r - static_cast<double>(inner) * inner);
    c.coveragePercent = disc > 0.0 ? (static_cast<double>(covered) / disc) * 100.0 : 0.0;
    return c;
}

// v3.5.25：已知「覆盖格数 / 覆盖区块数 / 重心」时直接构造候选 —— 不再重新逐区块调用谓词。
//   refine/抛光阶段每个候选原本要再跑一遍 countChunksInAnnulus（289 次间接调用），
//   120 个候选 ≈ 3.5 万次 → 这是精修阶段真正的大头。
AfkCandidate makeCandidateKnown(int x, int z, int r, int64_t covered, int coveredChunks, double gx, double gz,
                                int inner = 0)
{
    AfkCandidate c;
    c.x = x;
    c.z = z;
    c.coveredBlocks = covered;
    c.coveredChunks = coveredChunks;
    c.centroidX = gx;
    c.centroidZ = gz;
    const double ddx = static_cast<double>(x) - gx;
    const double ddz = static_cast<double>(z) - gz;
    c.centerDist = std::sqrt(ddx * ddx + ddz * ddz);
    c.chunkX = floorDiv16(x);
    c.chunkZ = floorDiv16(z);
    c.onChunkCorner = (x % 16 == 0) && (z % 16 == 0);
    const double disc = 3.14159265358979323846 *
                        (static_cast<double>(r) * r - static_cast<double>(inner) * inner);
    c.coveragePercent = disc > 0.0 ? (static_cast<double>(covered) / disc) * 100.0 : 0.0;
    return c;
}

// 从候选列表里挑选「互不相邻」的前 N 个（按覆盖降序、间距约束）
// v3.15.5（单人农场 CPU 精确性能研究）：排序改为「只排 32B 的排序键 + 原始下标」。
//   AfkCandidate 约 100+ 字节，种子模式下一次要排 4000 个（≈0.5~1.5 ms 全花在搬大结构体上）；
//   改成排 (score, centerDist, x, z, idx) 后按相同比较器逐个输出，比较序列与旧实现完全一致
//   （比较器只看这几个字段，初始顺序同为候选下标升序）⇒ 输出顺序与旧实现逐项相同。
//   keep 非空时在输出阶段跳过不满足条件的候选，等价于旧的「先过滤成 filtered 再排序」
//   （过滤不改变相对次序，故最终选择结果相同），同时省掉一次整表拷贝。
std::vector<AfkCandidate> pickSpread(std::vector<AfkCandidate>& all, int topN, int minSep,
                                     const std::atomic<bool>* cancel = nullptr,
                                     const std::function<bool(const AfkCandidate&)>* keep = nullptr)
{
    if (cancelRequested(cancel)) return {};
    struct PickKey {
        double w;      // 排序权重（coveredWeight>0 用它，否则用 coveredBlocks）
        double dist;   // centerDist
        int x = 0;
        int z = 0;
        uint32_t idx = 0;
    };
    std::vector<PickKey> keys(all.size());
    for (size_t i = 0; i < all.size(); ++i) {
        const AfkCandidate& c = all[i];
        PickKey& k = keys[i];
        k.w = (c.coveredWeight > 0.0) ? c.coveredWeight : static_cast<double>(c.coveredBlocks);
        k.dist = c.centerDist;
        k.x = c.x;
        k.z = c.z;
        k.idx = static_cast<uint32_t>(i);
    }
    std::sort(keys.begin(), keys.end(), [](const PickKey& a, const PickKey& b) {
        // v3.5.7：有加权值时按加权覆盖排（建农场时群系效率更关键），否则按面积
        if (std::abs(a.w - b.w) > 1e-9) return a.w > b.w;
        // 覆盖面积打平：优先取更靠近「覆盖区块重心」的点（对称、便于建造，且唯一可解释）
        if (std::abs(a.dist - b.dist) > 1e-9) return a.dist < b.dist;
        if (a.x != b.x) return a.x < b.x;
        return a.z < b.z;
    });
    std::vector<AfkCandidate> out;
    out.reserve(static_cast<size_t>((std::max)(0, topN)));
    const int sep2 = minSep * minSep;
    for (const PickKey& k : keys) {
        if (cancelRequested(cancel)) return {};
        const AfkCandidate& c = all[static_cast<size_t>(k.idx)];
        if (keep != nullptr && !(*keep)(c)) continue;
        bool far = true;
        for (const AfkCandidate& o : out) {
            const int dx = c.x - o.x, dz = c.z - o.z;
            if (dx * dx + dz * dz < sep2) { far = false; break; }
        }
        if (!far) continue;
        out.push_back(c);
        if (static_cast<int>(out.size()) >= topN) break;
    }
    return out;
}

// v3.5.14：严格 1 格统计的「行带」版本 —— dz ∈ [dzFrom, dzTo]。
//   各带结果相加 == 整圆/整环的结果（区块计数只在 countChunks 的那一带算一次）。
AfkPlanner::ExactMetrics measureRowsImpl(int blockX, int blockZ, const AfkPlanOptions& opt,
                                         const SlimeChunkPredicate& isSlime, int dzFrom, int dzTo,
                                         bool countChunks, const std::atomic<bool>* cancel = nullptr)
{
    AfkPlanner::ExactMetrics m;
    if (!isSlime || opt.radius <= 0) return m;
    const int inner = (std::max)(0, opt.innerRadius);
    const int64_t r2 = static_cast<int64_t>(inner) * inner;
    const int64_t R2 = static_cast<int64_t>(opt.radius) * opt.radius;
    const int r = opt.radius;
    dzFrom = (std::max)(dzFrom, -r);
    dzTo = (std::min)(dzTo, r);
    // 逐行：用圆方程求该行的 x 范围，再按「内圆外」跳过中间段
    for (int dz = dzFrom; dz <= dzTo; ++dz) {
        if (cancelRequested(cancel)) break;
        const int64_t remOut = R2 - static_cast<int64_t>(dz) * dz;
        if (remOut < 0) continue;
        int halfOut = static_cast<int>(std::sqrt(static_cast<double>(remOut)));
        while (static_cast<int64_t>(halfOut + 1) * (halfOut + 1) + static_cast<int64_t>(dz) * dz <= R2) ++halfOut;
        while (halfOut > 0 && static_cast<int64_t>(halfOut) * halfOut + static_cast<int64_t>(dz) * dz > R2) --halfOut;
        // 内圆：d² < inner² 的格子要排除 ⇒ 用 (inner²-1) 作为「可排除」的上界
        const int64_t remIn = r2 - 1 - static_cast<int64_t>(dz) * dz;
        int halfIn = -1;
        if (r2 > 0 && remIn >= 0) {
            halfIn = static_cast<int>(std::sqrt(static_cast<double>(remIn)));
            while (static_cast<int64_t>(halfIn + 1) * (halfIn + 1) + static_cast<int64_t>(dz) * dz <= r2 - 1) ++halfIn;
            while (halfIn > 0 && static_cast<int64_t>(halfIn) * halfIn + static_cast<int64_t>(dz) * dz > r2 - 1) --halfIn;
        }
        const int z = blockZ + dz;
        const int chunkZ = z >= 0 ? z / 16 : -((-z + 15) / 16);
        const auto scanSpan = [&](int x0, int x1) {
            if (x0 > x1) return;
            int x = blockX + x0;              // 绝对方块坐标（区块归属必须用绝对值算）
            const int xEnd = blockX + x1;
            while (x <= xEnd) {
                const int chunkX = x >= 0 ? x / 16 : -((-x + 15) / 16);
                const int spanEnd = (std::min)(xEnd, chunkX * 16 + 15);
                if (isSlime(chunkX, chunkZ)) {
                    const int count = spanEnd - x + 1;
                    m.coveredBlocks += count;
                    if (opt.weightAt) {
                        for (int bx = x; bx <= spanEnd; ++bx) {
                            const double wv = opt.weightAt(bx, z);
                            if (wv > 0.0) m.coveredWeight += wv;
                        }
                    } else {
                        m.coveredWeight += count;
                    }
                }
                x = spanEnd + 1;
            }
        };
        scanSpan(-halfOut, -(std::max)(1, halfIn + 1));
        scanSpan((std::max)(0, halfIn + 1), halfOut);
    }
    if (!countChunks) return m;
    if (cancelRequested(cancel)) return m;   // 取消后不再跑额外的整环区块统计
    // 触及的区块数（用于展示）
    double gx = 0.0, gz = 0.0;
    m.coveredChunks = countChunksInAnnulus(blockX, blockZ, inner, opt.radius, isSlime, &gx, &gz);
    const double area = 3.14159265358979323846 *
                        (static_cast<double>(opt.radius) * opt.radius - static_cast<double>(inner) * inner);
    m.coveragePercent = area > 0.0 ? (static_cast<double>(m.coveredBlocks) / area) * 100.0 : 0.0;
    return m;
}

} // namespace

std::vector<AfkCandidate> AfkPlanner::plan(const AfkPlanOptions& opt, const SlimeChunkPredicate& isSlime,
                                            const std::atomic<bool>* cancel)
{
    std::vector<AfkCandidate> none;
    // 注：gpuError 的清空由调用方在每次 plan 之前完成；plan 内部的多阶段调用会保留早先的错误。
    if (cancelRequested(cancel)) return none;
    if (!requireStrictGpuReady(opt)) return none;
    if (!isSlime || !opt.area.valid() || opt.radius <= 0 || opt.topN <= 0) return none;

    int bx0, bz0, bx1, bz1;
    chunkRectToBlocks(opt.area, bx0, bz0, bx1, bz1);
    // v3.5.17：这里原来是 int 乘法 —— 320000x320000 直接溢出成负数，超大范围会静默返回 0 个候选
    if (static_cast<long long>(bx1 - bx0 + 1) * static_cast<long long>(bz1 - bz0 + 1) <= 0) return none;

    // 计算窗口 = 候选范围 + 半径 + 1 区块（圆会越界，窗口外按 0 计）
    const int pad = opt.radius + 16;
    const int w = (bx1 + pad) - (bx0 - pad) + 1;
    const int h = (bz1 + pad) - (bz0 - pad) + 1;
    const bool weightedIn = static_cast<bool>(opt.weightAt);
    // v3.5.13：加权模式曾一律走「区块级粗扫 + 1 格核精修 + 前 12 名抛光」以省 CPU 时间。
    // v3.19.0（strict-backend）：加权小块级前缀/环带覆盖现在也能在 GPU 上执行
    //   （annulusCoverage + 加权前缀和，与 CPU annulusRows 逐值等价），所以加权模式在
    //   窗口装得进块级精确路径时改回精确路径 —— CPU 模式走同一路径的 CPU 参考实现，
    //   GPU 严格模式走 GPU 覆盖，两者结果逐位一致。加权前缀的窗口上限是 1024 方块。
    const int exactLimit = weightedIn ? (std::min)(opt.maxWindowBlocks, 1024)
                                      : opt.maxWindowBlocks;
    if (opt.forceCoarse || opt.scatterSamples > 0 || w <= 0 || h <= 0 || w > exactLimit || h > exactLimit) {
        // v3.5.6：范围很大时改走「区块级粗扫 + 局部精修」（半径仍是固定 R）
        // v3.15.x：撒点抽取固定走粗扫路径（内部随机撒点），不走块级精确路径。
        return planChunkCoarse(opt, isSlime, cancel);
    }
    return planExactBlockLevel(opt, isSlime, cancel);
}

// 块级精确路径：方块分辨率前缀和 + 粗扫 + ±step 精修（窗口上限见下）
std::vector<AfkCandidate> AfkPlanner::planExactBlockLevel(const AfkPlanOptions& opt,
                                                          const SlimeChunkPredicate& isSlime,
                                                          const std::atomic<bool>* cancel)
{
    std::vector<AfkCandidate> none;
    if (!isSlime || !opt.area.valid() || opt.radius <= 0 || opt.topN <= 0) return none;
    if (cancel && cancel->load(std::memory_order_relaxed)) return none;
    int bx0, bz0, bx1, bz1;
    chunkRectToBlocks(opt.area, bx0, bz0, bx1, bz1);
    if ((bx1 - bx0 + 1) * (bz1 - bz0 + 1) <= 0) return none;

    const int pad = opt.radius + 16;
    const int wx0 = bx0 - pad, wz0 = bz0 - pad;
    const int wx1 = bx1 + pad, wz1 = bz1 + pad;
    const int w = wx1 - wx0 + 1;
    const int h = wz1 - wz0 + 1;
    if (w <= 0 || h <= 0 || w > (std::max)(opt.maxWindowBlocks, 2048) ||
        h > (std::max)(opt.maxWindowBlocks, 2048))
        return none;
    const bool weightedIn = static_cast<bool>(opt.weightAt);

    // 1) 占用图（区块 → 16x16 格）
    std::vector<uint8_t> occv(static_cast<size_t>(w) * h, 0);
    const int c0x = floorDiv16(wx0), c1x = floorDiv16(wx1);
    const int c0z = floorDiv16(wz0), c1z = floorDiv16(wz1);
    for (int chz = c0z; chz <= c1z; ++chz) {
        if (cancel && cancel->load(std::memory_order_relaxed)) return none;
        for (int chx = c0x; chx <= c1x; ++chx) {
            if (!isSlime(chx, chz)) continue;
            const int sx = (std::max)(chx * 16, wx0);
            const int ex = (std::min)(chx * 16 + 15, wx1);
            const int sz = (std::max)(chz * 16, wz0);
            const int ez = (std::min)(chz * 16 + 15, wz1);
            for (int z = sz; z <= ez; ++z) {
                uint8_t* row = occv.data() + static_cast<size_t>(z - wz0) * w + (sx - wx0);
                std::fill(row, row + (ex - sx + 1), static_cast<uint8_t>(1));
            }
        }
    }

    // 2) 二维前缀和
    Occupancy occ;
    occ.x0 = wx0;
    occ.z0 = wz0;
    occ.w = w;
    occ.h = h;
    occ.sum.assign(static_cast<size_t>(w + 1) * (h + 1), 0);
    for (int z = 0; z < h; ++z) {
        if (cancel && cancel->load(std::memory_order_relaxed) && (z & 63) == 0) return none;
        int32_t rowAcc = 0;
        const uint8_t* src = occv.data() + static_cast<size_t>(z) * w;
        int32_t* cur = occ.sum.data() + static_cast<size_t>(z + 1) * (w + 1);
        const int32_t* prev = occ.sum.data() + static_cast<size_t>(z) * (w + 1);
        for (int x = 0; x < w; ++x) {
            rowAcc += src[x];
            cur[x + 1] = prev[x + 1] + rowAcc;
        }
    }

    // 2b) v3.5.2（任务 3）：加权模式 —— 再建一张千分比前缀和（窗口上限 1024 方块）
    const bool weighted = weightedIn;
    Weighted wt;
    if (weighted) {
        if (w > 1024 || h > 1024) {
            // 理论上到不了这里（上面的 exactLimit 已把超限窗口交给粗扫路径），保底不乱算
            std::fprintf(stderr, "[环形] 加权模式窗口过大（%dx%d，上限 1024）\n", w, h);
            return none;
        }
        wt.x0 = wx0;
        wt.z0 = wz0;
        wt.w = w;
        wt.h = h;
        wt.sum.assign(static_cast<size_t>(w + 1) * (h + 1), 0);
        for (int z = 0; z < h; ++z) {
            if (cancel && cancel->load(std::memory_order_relaxed) && (z & 63) == 0) return none;
            int32_t rowAcc = 0;
            const uint8_t* src = occv.data() + static_cast<size_t>(z) * w;
            int32_t* cur = wt.sum.data() + static_cast<size_t>(z + 1) * (w + 1);
            const int32_t* prev = wt.sum.data() + static_cast<size_t>(z) * (w + 1);
            const int bz = wz0 + z;
            for (int x = 0; x < w; ++x) {
                if (src[x]) {
                    const double wv = opt.weightAt(wx0 + x, bz);
                    const int milli = static_cast<int>(std::lround((std::max)(0.0, (std::min)(4.0, wv)) * 1000.0));
                    rowAcc += milli;
                }
                cur[x + 1] = prev[x + 1] + rowAcc;
            }
        }
    }

    // 3) 粗扫（coarseStep 格）→ 取局部最优若干
    const int step = (std::max)(1, opt.coarseStep);
    const int64_t r2 = static_cast<int64_t>(opt.radius) * opt.radius;
    struct Coarse {
        int x, z;
        int64_t cov;   // 排序用分数：加权模式为「千分比加权格数」，否则为格数
        int64_t blocks; // 未加权格数（展示用）
    };
    std::vector<Coarse> coarse;
    coarse.reserve(static_cast<size_t>((bx1 - bx0) / step + 1) * ((bz1 - bz0) / step + 1));
    // v3.6.21：轮廓表只建一次，粗扫里复用（原来每个候选都重算 sqrt）
    const DiskRows coarseOuterRows = makeDiskRowsR2(static_cast<int64_t>(opt.radius) * opt.radius);
    const DiskRows coarseInnerRows =
        (opt.innerRadius > 0) ? makeDiskRowsR2(static_cast<int64_t>(opt.innerRadius) * opt.innerRadius - 1)
                              : DiskRows{};
    const DiskRows* coarseInnerPtr = (opt.innerRadius > 0 && coarseInnerRows.valid()) ? &coarseInnerRows : nullptr;
    // v3.16.x: GPU 主开关开启时不再看中心数量/预期速度；只要 GPU 可用就尝试 GPU。
    // v3.19.0（strict-backend）：
    //   * 加权粗扫现在同样走 GPU annulusCoverage —— 传入“加权前缀和”wt.sum（千分比整数），
    //     annulus_cov 内核只对前缀值做环带求和，与 CPU annulusRows(occ, &wt, …) 逐值等价，
    //     因此加权/非加权粗扫都由 GPU 完成，结果与 CPU 模式逐位一致。
    //   * 严格模式（gpuRequired）调用失败 ⇒ 记录 gpuError 并立即中止，不再回退 CPU。
    bool coarseDoneByGpu = false;
    const int64_t anchorCols = static_cast<int64_t>(bx1 - bx0) / step + 1;
    const int64_t anchorRows = static_cast<int64_t>(bz1 - bz0) / step + 1;
    const int64_t anchorCount = anchorCols * anchorRows;
    if (opt.gpuScan != nullptr && opt.gpuScan->available()) {
        // 加权：wt.sum 是「环带内每格权重（千分比，0..4000）」的二维前缀和；
        //       非加权：occ.sum 是「史莱姆格」的二维前缀和。两者布局/类型完全相同。
        const int* gpuPref = weighted ? wt.sum.data() : occ.sum.data();
        static thread_local std::vector<int> gpuCov;
        std::string gpuErr;
        const auto tGpu0 = std::chrono::steady_clock::now();
        const bool gpuOk = gpuAnnulusCoverage(
            opt, gpuPref, w, h, wx0, wz0, step, static_cast<int>(anchorCols),
            static_cast<int>(anchorRows), bx0, bz0, opt.innerRadius, opt.radius, gpuCov, &gpuErr);
        const double gpuCallMs = std::chrono::duration<double, std::milli>(
                                     std::chrono::steady_clock::now() - tGpu0)
                                     .count();
        if (std::getenv("SLIME_DEBUG")) {
            std::fprintf(stderr, "[环形] GPU 覆盖调用耗时 %.2f ms（%lld 中心）\n", gpuCallMs,
                         static_cast<long long>(anchorCount));
        }
        if (!gpuOk && std::getenv("SLIME_DEBUG")) {
            std::fprintf(stderr, "[环形] GPU 覆盖不可用（回退 CPU）：%s\n", gpuErr.c_str());
        }
        if (gpuOk) {
            coarseDoneByGpu = true;
            if (std::getenv("SLIME_DEBUG")) {
                std::fprintf(stderr, "[环形] 粗扫改用 GPU%s：%lld 个中心（%dx%d）\n",
                             weighted ? "（加权前缀）" : "", static_cast<long long>(anchorCount), w, h);
            }
            for (int iz = 0; iz < static_cast<int>(anchorRows); ++iz) {
                if (cancelRequested(cancel)) return none;
                for (int ix = 0; ix < static_cast<int>(anchorCols); ++ix) {
                    // 非加权：GPU 返回史莱姆格数；加权：返回 wsum（千分比）。
                    const int64_t value = gpuCov[static_cast<size_t>(iz) * anchorCols + ix];
                    if (value <= 0) continue;
                    coarse.push_back({ bx0 + ix * step, bz0 + iz * step, value,
                                       weighted ? 0 : value });
                }
            }
        } else if (opt.gpuRequired) {
            strictGpuFail(opt, "环形粗扫 GPU annulusCoverage 失败：" + gpuErr);
            return none;
        }
    }
    if (!coarseDoneByGpu) {
        // v3.16.x CPU: exact block scan is read-only after prefix build.
        // Parallelize anchor rows and keep row-major append order so tie ordering is unchanged.
        const int zRows = static_cast<int>((bz1 - bz0) / step) + 1;
        std::vector<std::vector<Coarse>> rowHits(static_cast<size_t>(zRows));
#pragma omp parallel for schedule(dynamic, 1) num_threads(plannerThreads())
        for (int zi = 0; zi < zRows; ++zi) {
            if (cancelRequested(cancel)) continue;
            const int z = bz0 + zi * step;
            auto& local = rowHits[static_cast<size_t>(zi)];
            int anchorGuard = 0;
            for (int x = bx0; x <= bx1; x += step) {
                if ((++anchorGuard & 255) == 0 && cancelRequested(cancel)) break;
                int64_t blocks = 0, wsum = 0;
                annulusRows(occ, weighted ? &wt : nullptr, x, z, coarseOuterRows, coarseInnerPtr, blocks,
                            wsum);
                if (blocks <= 0) continue;
                const int64_t cov = weighted ? wsum : blocks;
                if (cov > 0) local.push_back({ x, z, cov, blocks });
            }
        }
        if (cancelRequested(cancel)) return none;
        for (auto& row : rowHits) coarse.insert(coarse.end(), row.begin(), row.end());
    }
    if (coarse.empty()) return none;
    if (cancelRequested(cancel)) return none;
    std::sort(coarse.begin(), coarse.end(), [](const Coarse& a, const Coarse& b) { return a.cov > b.cov; });
    if (cancelRequested(cancel)) return none;

    // 4) 最大覆盖平台 + 其几何重心：面积打平时取重心附近（对称、便于建造；2x2 阵即四区块角点）
    const int64_t covMax = coarse.front().cov;
    double gx = 0.0, gz = 0.0;
    int plateauN = 0;
    for (const Coarse& p : coarse) {
        if (p.cov != covMax) continue;
        gx += p.x; gz += p.z; ++plateauN;
    }
    if (plateauN > 0) { gx /= plateauN; gz /= plateauN; }

    // 5) 精修顺序：平台内离重心近的先精修；平台外按覆盖降序
    std::vector<Coarse> order = coarse;
    if (cancelRequested(cancel)) return none;
    std::sort(order.begin(), order.end(), [&](const Coarse& a, const Coarse& b) {
        const bool aTop = (a.cov == covMax), bTop = (b.cov == covMax);
        if (aTop != bTop) return aTop;
        if (aTop) {
            const double da = std::hypot(static_cast<double>(a.x) - gx, static_cast<double>(a.z) - gz);
            const double db = std::hypot(static_cast<double>(b.x) - gx, static_cast<double>(b.z) - gz);
            if (std::abs(da - db) > 1e-9) return da < db;
        } else if (a.cov != b.cov) {
            return a.cov > b.cov;
        }
        return a.x < b.x;
    });

    // 6) 1 格精修（±step 邻域）+ 非极大值抑制
    std::vector<AfkCandidate> refined;
    const int keep = (std::max)(opt.topN * 8, 24);
    // v3.19.0（strict-backend）：严格 GPU 模式下，±step 邻域的环带覆盖同样由 GPU 计算
    //   （每次调用一个 (2*step+1)² 小网格；加权走 wt 前缀，非加权走 occ 前缀）——
    //   结果是 CPU annulusBoth 的逐值等价实现，但不再用 CPU 做覆盖累加。
    //   非严格模式保留原来的 CPU 精修（既有性能/行为不变）。
    const bool gpuRefine = opt.gpuRequired;
    std::unique_ptr<GpuBusyScope> refineBusy;
    if (gpuRefine) refineBusy = std::make_unique<GpuBusyScope>(opt);
    for (const Coarse& c0 : order) {
        if (cancel && cancel->load(std::memory_order_relaxed)) return none;
        if (static_cast<int>(refined.size()) >= keep) break;
        bool tooClose = false;
        const int sep2 = (std::max)(step, opt.minSeparation) * (std::max)(step, opt.minSeparation);
        for (const AfkCandidate& k : refined) {
            const int dx = c0.x - k.x, dz = c0.z - k.z;
            if (dx * dx + dz * dz < sep2) { tooClose = true; break; }
        }
        if (tooClose) continue;
        int bestX = c0.x, bestZ = c0.z;
        int64_t bestCov = -1;
        int64_t bestBlocks = 0;
        if (gpuRefine) {
            const int side = 2 * step + 1;
            const int gx0 = c0.x - step, gz0 = c0.z - step;
            std::vector<int> gpuBlocks, gpuWeights;
            std::string gerr;
            bool ok = gpuAnnulusCoverage(opt, occ.sum.data(), w, h, wx0, wz0, 1, side, side,
                                         gx0, gz0, opt.innerRadius, opt.radius, gpuBlocks, &gerr);
            if (ok && weighted)
                ok = gpuAnnulusCoverage(opt, wt.sum.data(), w, h, wx0, wz0, 1, side, side,
                                        gx0, gz0, opt.innerRadius, opt.radius, gpuWeights, &gerr);
            if (!ok) {
                strictGpuFail(opt, "环形 1 格精修 GPU annulusCoverage 失败：" + gerr);
                return none;
            }
            for (int dz = -step; dz <= step; ++dz) {
                if (cancelRequested(cancel)) return none;
                for (int dx = -step; dx <= step; ++dx) {
                    const int x = c0.x + dx, z = c0.z + dz;
                    if (x < bx0 || x > bx1 || z < bz0 || z > bz1) continue;
                    const size_t idx = static_cast<size_t>(dz + step) * side + (dx + step);
                    const int64_t blocks = gpuBlocks[idx];
                    const int64_t wsum = weighted ? gpuWeights[idx] : 0;
                    const int64_t cov = weighted ? wsum : blocks;
                    if (cov > bestCov) { bestCov = cov; bestBlocks = blocks; bestX = x; bestZ = z; }
                }
            }
        } else {
            for (int dz = -step; dz <= step; ++dz) {
                if (cancelRequested(cancel)) return none;
                for (int dx = -step; dx <= step; ++dx) {
                    if (cancelRequested(cancel)) return none;
                    const int x = c0.x + dx, z = c0.z + dz;
                    if (x < bx0 || x > bx1 || z < bz0 || z > bz1) continue;
                    int64_t blocks = 0, wsum = 0;
                    annulusBoth(occ, weighted ? &wt : nullptr, x, z, opt.innerRadius, opt.radius, blocks, wsum);
                    const int64_t cov = weighted ? wsum : blocks;
                    if (cov > bestCov) { bestCov = cov; bestBlocks = blocks; bestX = x; bestZ = z; }
                }
            }
        }
        if (bestCov <= 0 || bestBlocks <= 0) continue;
        if (cancelRequested(cancel)) return none;
        AfkCandidate cand = makeCandidate(bestX, bestZ, opt.radius, bestBlocks, isSlime);
        cand.coveredWeight = weighted ? (static_cast<double>(bestCov) / 1000.0)
                                      : static_cast<double>(bestBlocks);
        cand.avgWeight = bestBlocks > 0 ? cand.coveredWeight / static_cast<double>(bestBlocks) : 0.0;
        refined.push_back(cand);
    }
    if (opt.minCoverage > 0.0) {
        // v3.5.11：最小覆盖率只做筛选，结果数量仍受「目标数量」约束（此前会返回全部达标项，
        // 小范围+低阈值时一次刷出几十个站位，与用户设置的 8 个不符）
        // v3.15.5：过滤在 pickSpread 输出阶段完成（不再整表拷贝 filtered）。
        const double minCov = opt.minCoverage;
        const std::function<bool(const AfkCandidate&)> keep = [minCov](const AfkCandidate& cd) {
            return cd.coveragePercent / 100.0 >= minCov;
        };
        return pickSpread(refined, opt.topN, opt.minSeparation, cancel, &keep);
    }
    return pickSpread(refined, opt.topN, opt.minSeparation, cancel);
}

std::vector<AfkCandidate> AfkPlanner::planForSeed(const AfkPlanOptions& opt, Version version, int64_t worldSeed)
{
    AfkPlanOptions o = opt;
    o.version = version;
    o.worldSeed = worldSeed;
    return plan(o, [version, worldSeed](int cx, int cz) {
        return SlimeEngine::isSlimeChunk(version, worldSeed, cx, cz);
    });
}

int64_t AfkPlanner::slimeBlocksInArea(const Rect& chunkArea, const SlimeChunkPredicate& isSlime)
{
    if (!isSlime || !chunkArea.valid()) return 0;
    int64_t n = 0;
    for (int z = chunkArea.minZ; z <= chunkArea.maxZ; ++z) {
        for (int x = chunkArea.minX; x <= chunkArea.maxX; ++x) {
            if (isSlime(x, z)) n += 256;
        }
    }
    return n;
}

double AfkPlanner::approximateAnnulusWeight(int chunkX, int chunkZ, int innerRadius, int outerRadius,
                                            const SlimeChunkPredicate& isSlime,
                                            const std::function<double(int, int)>& weightAt)
{
    if (!isSlime || !weightAt || innerRadius < 0 || outerRadius <= innerRadius) return 0.0;
    const int radiusChunks = (outerRadius + 15) / 16;
    const int bx = chunkX * 16 + 8;
    const int bz = chunkZ * 16 + 8;
    const int inner2 = innerRadius * innerRadius;
    const int outer2 = outerRadius * outerRadius;
    double area = 0.0;
    for (int dz = -radiusChunks; dz <= radiusChunks; ++dz) {
        for (int dx = -radiusChunks; dx <= radiusChunks; ++dx) {
            const int rho2 = dx * dx * 256 + dz * dz * 256;
            if (rho2 < inner2 || rho2 > outer2) continue;
            if (!isSlime(chunkX + dx, chunkZ + dz)) continue;
            const double w = weightAt(bx + dx * 16, bz + dz * 16);
            if (w <= 0.0) continue;
            area += w * 256.0;
        }
    }
    return area;
}

AfkPlanner::FixedHeightBest AfkPlanner::refineFixedHeightWeighted(
    int blockX, int blockZ, int searchRadius, int innerRadius, int outerRadius,
    const SlimeChunkPredicate& isSlime, const std::function<double(int, int)>& weightAt,
    int fixedHeight)
{
    FixedHeightBest best;
    if (!isSlime || !weightAt || searchRadius < 0 || innerRadius < 0 || outerRadius <= innerRadius)
        return best;
    const int inner2 = innerRadius * innerRadius;
    const int outer2 = outerRadius * outerRadius;
    const int h2 = fixedHeight * fixedHeight;
    const int win = outerRadius + searchRadius;
    struct Block {
        int rx, rz;
        double w;
    };
    std::vector<Block> blocks;
    blocks.reserve(static_cast<size_t>(win) * 2 * 64);
    for (int dz = -win; dz <= win; ++dz) {
        for (int dx = -win; dx <= win; ++dx) {
            const int wx = blockX + dx, wz = blockZ + dz;
            const int cx = floorDiv16(wx), cz = floorDiv16(wz);
            if (!isSlime(cx, cz)) continue;
            const double w = weightAt(wx, wz);
            if (w > 0.0) blocks.push_back(Block{ dx, dz, w });
        }
    }
    for (int oz = -searchRadius; oz <= searchRadius; ++oz) {
        for (int ox = -searchRadius; ox <= searchRadius; ++ox) {
            double area = 0.0;
            for (const auto& b : blocks) {
                const int rx = b.rx - ox, rz = b.rz - oz;
                const int d2 = rx * rx + rz * rz + h2;
                if (d2 < inner2 || d2 > outer2) continue;
                area += b.w;
            }
            if (!best.valid || area > best.area) {
                best.valid = true;
                best.area = area;
                best.x = blockX + ox;
                best.z = blockZ + oz;
            }
        }
    }
    return best;
}

AfkCandidate AfkPlanner::evaluate(int blockX, int blockZ, int radius, const SlimeChunkPredicate& isSlime)
{    if (!isSlime || radius <= 0) return AfkCandidate{};
    int64_t cov = 0;
    const int64_t r2 = static_cast<int64_t>(radius) * radius;
    const int c0x = floorDiv16(blockX - radius), c1x = floorDiv16(blockX + radius);
    const int c0z = floorDiv16(blockZ - radius), c1z = floorDiv16(blockZ + radius);
    for (int chz = c0z; chz <= c1z; ++chz) {
        for (int chx = c0x; chx <= c1x; ++chx) {
            if (!isSlime(chx, chz)) continue;
            const int bx0 = chx * 16, bz0 = chz * 16;
            for (int z = bz0; z < bz0 + 16; ++z) {
                const int dz = z - blockZ;
                const int64_t rem = r2 - static_cast<int64_t>(dz) * dz;
                if (rem < 0) continue;
                int w = static_cast<int>(std::sqrt(static_cast<double>(rem)));
                while (static_cast<int64_t>(w + 1) * (w + 1) + static_cast<int64_t>(dz) * dz <= r2) ++w;
                while (w > 0 && static_cast<int64_t>(w) * w + static_cast<int64_t>(dz) * dz > r2) --w;
                const int lo = (std::max)(bx0, blockX - w);
                const int hi = (std::min)(bx0 + 15, blockX + w);
                if (hi >= lo) cov += (hi - lo + 1);
            }
        }
    }
    return makeCandidate(blockX, blockZ, radius, cov, isSlime);
}

int AfkPlanner::coarseChunkStride(int spanChunks)
{
    // 目标：粗扫候选数 ≤ 约 200 万（1.2M~2M 时约 0.3~0.6 秒）
    const double target = 2000000.0;
    const double area = (std::max)(1.0, static_cast<double>(spanChunks) * spanChunks);
    const int s = static_cast<int>(std::ceil(std::sqrt(area / target)));
    return (std::max)(1, s);
}

int AfkPlanner::threadPoolSize() noexcept
{
    return plannerThreads();
}

int AfkPlanner::rankingGridScale(int spanChunks) noexcept
{
    // 只影响排序：单次采样格数控制在约 2500 以内（1:64 约 100 区块内、1:128 约 200 区块内、
    // 1:256 约 400 区块内，更大的范围用 1:512）。
    //   注意不要为了省采样把 400 区块档压到 1:128 —— 实测那一档的最优点会明显变差（1:256 反而与 1:64 一致）。
    const double blocks = (std::max)(1.0, static_cast<double>(spanChunks) * 16.0);
    for (int scale : { 64, 128, 256, 512, 1024, 2048, 4096 }) {
        const double cells = blocks / scale + 2.0;
        if (cells * cells <= 2500.0) return scale;
    }
    return 4096;
}

// v3.5.12：按区块内 16x16 子偏移预计算「环带 ∩ 区块单元」的精确交叠格数。
// 与 measureExact 完全同一口径（整数格、中心 = 挂机点方块本身），因此精修结果就是 1 格精确值。
// 索引：[ (sz*16+sx) * kk * kk + (dj+k) * kk + (di+k) ]，kk = 2k+1，k = ceil(R/16)
// v3.5.25：转置布局 —— subKT[off * 256 + (sz*16+sx)]。
//   精修时对「一个史莱姆格」读 256 个亚格计数是**连续 512 字节**（旧布局要跨 256 个核各跳 1156 字节），
//   一个候选的核数据访存从 ~148 KB 降到 ~15 KB，能进 L1。
static const std::vector<int16_t>& subOffsetKernels(int R, int inner);   // 前向声明（转置版要用）

static const std::vector<int16_t>& subOffsetKernelsT(int R, int inner)
{
    static std::mutex mu;
    static std::unordered_map<int64_t, std::vector<int16_t>> cache;
    const int64_t key = static_cast<int64_t>(R) * 1000 + inner;
    std::lock_guard<std::mutex> lk(mu);
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;

    const std::vector<int16_t>& src = subOffsetKernels(R, inner);
    const int k = (R + 15) / 16;
    const int kk = 2 * k + 1;
    const size_t nOff = static_cast<size_t>(kk) * kk;
    std::vector<int16_t> dst(nOff * 256, 0);
    for (int s = 0; s < 256; ++s) {
        const int16_t* kbase = src.data() + static_cast<size_t>(s) * nOff;
        for (size_t off = 0; off < nOff; ++off) dst[off * 256 + static_cast<size_t>(s)] = kbase[off];
    }
    auto res = cache.emplace(key, std::move(dst));
    return res.first->second;
}

static const std::vector<int16_t>& subOffsetKernels(int R, int inner)
{
    static std::mutex mu;
    static std::unordered_map<int64_t, std::vector<int16_t>> cache;
    const int64_t key = static_cast<int64_t>(R) * 1000 + inner;
    std::lock_guard<std::mutex> lk(mu);
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    const int k = (R + 15) / 16;
    const int kk = 2 * k + 1;
    std::vector<int16_t> K(static_cast<size_t>(256) * kk * kk, 0);
    const int64_t R2 = static_cast<int64_t>(R) * R;
    const int64_t r2 = static_cast<int64_t>((std::max)(0, inner)) * (std::max)(0, inner);
    // v3.5.13：256 个子偏移核其实是同一张「方块级环带掩码」在不同位置的 16x16 盒和，
    //   所以先建掩码的积分图，之后每格只要 4 次查表（旧实现每格 256 次距离判定，
    //   单线程约 30ms → 现在约 2ms）。
    const int half = k * 16 + 15;               // 掩码覆盖的方块偏移范围 [-half, half]
    const int n = 2 * half + 1;
    std::vector<int32_t> integ(static_cast<size_t>(n + 1) * (n + 1), 0);
    for (int z = 0; z < n; ++z) {
        const int64_t dz = static_cast<int64_t>(z - half);
        const int64_t dz2 = dz * dz;
        int32_t rowSum = 0;
        const size_t row = static_cast<size_t>(z + 1) * (n + 1);
        const size_t prev = static_cast<size_t>(z) * (n + 1);
        for (int x = 0; x < n; ++x) {
            const int64_t dx = static_cast<int64_t>(x - half);
            const int64_t d2 = dx * dx + dz2;
            if (d2 <= R2 && d2 >= r2) ++rowSum;
            integ[row + static_cast<size_t>(x) + 1] = integ[prev + static_cast<size_t>(x) + 1] + rowSum;
        }
    }
    const int strideI = n + 1;
    const auto boxSum = [&integ, strideI, half](int x0, int z0) -> int32_t {
        const int a = x0 + half, b = z0 + half;   // 左上角（掩码坐标）
        const int c = a + 16, d = b + 16;
        return integ[static_cast<size_t>(d) * strideI + c] - integ[static_cast<size_t>(b) * strideI + c] -
               integ[static_cast<size_t>(d) * strideI + a] + integ[static_cast<size_t>(b) * strideI + a];
    };
    for (int sz = 0; sz < 16; ++sz) {
        for (int sx = 0; sx < 16; ++sx) {
            int16_t* kbase = K.data() + (static_cast<size_t>(sz) * 16 + sx) * kk * kk;
            for (int dj = -k; dj <= k; ++dj) {
                const int z0 = dj * 16 - sz;
                int16_t* krow = kbase + static_cast<size_t>(dj + k) * kk;
                for (int di = -k; di <= k; ++di) krow[di + k] = static_cast<int16_t>(boxSum(di * 16 - sx, z0));
            }
        }
    }
    auto ins = cache.emplace(key, std::move(K));
    return ins.first->second;
}

// v3.5.6：大范围环形规划 —— 区块级卷积粗扫 + 局部 1 格精修
// v3.5.16：范围不再卡 4096x4096（跟随「半径」设定值）；粗扫改成按 z 带流式处理 ——
//   峰值内存与范围大小无关（每带 (spanX+2k) × (bandRows+2k)），精修/抛光按需取局部窗口。
std::vector<AfkCandidate> AfkPlanner::planChunkCoarse(const AfkPlanOptions& opt, const SlimeChunkPredicate& isSlime,
                                                      const std::atomic<bool>* cancel)
{
    std::vector<AfkCandidate> none;
    if (cancel && cancel->load(std::memory_order_relaxed)) return none;
    // v3.19.0（strict-backend）：严格 GPU 入口校验（缺会话/不可用/非物理 GPU/cache 输入 ⇒ 直接失败）。
    if (!requireStrictGpuReady(opt)) return none;
    if (!isSlime || !opt.area.valid() || opt.radius <= 0 || opt.topN <= 0) return none;
    const int ax0 = opt.area.minX, ax1 = opt.area.maxX;
    const int az0 = opt.area.minZ, az1 = opt.area.maxZ;
    const int spanX = ax1 - ax0 + 1, spanZ = az1 - az0 + 1;
    if (spanX <= 0 || spanZ <= 0) return none;
    // v3.5.19：范围跟随输入半径，不再卡 4 亿区块。
    //   快速模式（抽样）成本与面积无关；精确模式（逐区块）才与面积成正比，这里给一个物理上限防止跑飞。
    const long long totalCells = static_cast<long long>(spanX) * static_cast<long long>(spanZ);
    // v3.10.12.11：上限必须覆盖 Java 整图（±1,875,000 ⇒ 3,750,001² ≈ 1.406e13 格）；
    // 快速/抽样模式成本与面积无关，原先 4e12 会把全图静默变成 0 个候选。
    if (totalCells > 16000000000000LL) {   // 1.6e13 区块 ≈ Java 整图上限 + 余量
        std::fprintf(stderr, "[环形] 范围超出物理上限（%dx%d 区块）\n", spanX, spanZ);
        return none;
    }

    // v3.18.x：精确档不再设置 400 万格硬上限。候选命中表按 z 带/列带只保留
    //   top-M（Mplan/M），内存有界；超大范围只增加扫描时间，不增加候选表规模。
    //   取消检查按带/批次执行，取消后不提交半成品结果。

    const int R = opt.radius;
    // v3.5.13：窗口其实装得进块级精确路径时优先给精确解。注意这里只在「直接调用本函数」时生效 ——
    //   plan() 对加权模式已经直接选择本函数，所以不会再绕回精确路径（也就不可能递归）。
    {
        const int padB = R + 16;
        const long long wB = static_cast<long long>(spanX) * 16 + 2LL * padB;
        const long long hB = static_cast<long long>(spanZ) * 16 + 2LL * padB;
        // v3.19.0：与 plan() 的路由一致（加权精确路径窗口上限 1024 方块）。
        const long long exactLimit = static_cast<bool>(opt.weightAt) ? 1024 : 2048;
        if (!opt.forceCoarse && opt.scatterSamples <= 0 && opt.seedCandidates.empty() && wB <= exactLimit &&
            hB <= exactLimit) {
            AfkPlanOptions bigger = opt;
            bigger.maxWindowBlocks = static_cast<int>(exactLimit);
            return planExactBlockLevel(bigger, isSlime, cancel);
        }
    }
    const int k = (R + 15) / 16;                 // 半径跨越的区块数
    const int kk = 2 * k + 1;
    const bool weighted = static_cast<bool>(opt.weightAt);
    // v3.15.5：整行批量判定回调（字节 / 64 位打包版）——占用与精修阶段共用。
    const bool haveRowSlime = static_cast<bool>(opt.rowSlime);
    const bool haveRowWords = static_cast<bool>(opt.rowSlimeWords);

    // 2) 粗扫：按 z 带流式（内存与范围无关）
    struct Hit {
        int64_t score;
        int cx, cz;
    };
    // 命中全序（分数降序、cx 升序、cz 升序）；锚点位置唯一 ⇒ 严格全序。
    const auto hitBetter = [](const Hit& a, const Hit& b) {
        if (a.score != b.score) return a.score > b.score;
        if (a.cx != b.cx) return a.cx < b.cx;
        return a.cz < b.cz;
    };
    std::vector<Hit> hits;
    int stride = 1;
    const int nThreads = plannerThreads();
    auto stageT0 = std::chrono::steady_clock::now();
    // v3.19.0（strict-ring-weighted）：GPU 加权采样使用的 int32 千分比权重表（延迟构建、整个 plan 共用）。
    //   GUI 默认提供 AfkWeightGrid（stepBlocks=gs，与 weightAt lambda 的 floorDiv 映射逐值一致）；
    //   其它调用方按 weightAt 铺逐区块表（仅对史莱姆区块调用 weightAt，与 CPU emitChunk 一致）。
    //   同一张表同时服务：加权流式粗扫（kernSum）与加权 1 格精修（subOffsetKernels 的 256 个子偏移核）。
    std::vector<int32_t> gpuWeightTable;
    int gpuWeightStep = 16, gpuWeightOX = 0, gpuWeightOZ = 0, gpuWeightW = 0, gpuWeightH = 0;
    bool gpuWeightsBuilt = false;
    const auto ensureGpuWeights = [&]() -> bool {
        if (gpuWeightsBuilt || !weighted) return true;
        if (opt.weightGrid.valid()) {
            gpuWeightStep = opt.weightGrid.stepBlocks;
            gpuWeightOX = opt.weightGrid.x0;
            gpuWeightOZ = opt.weightGrid.z0;
            gpuWeightW = opt.weightGrid.w;
            gpuWeightH = opt.weightGrid.h;
            gpuWeightTable.resize(static_cast<size_t>(gpuWeightW) * gpuWeightH);
            for (size_t i = 0; i < gpuWeightTable.size(); ++i) {
                const double wv = static_cast<double>(opt.weightGrid.values[i]);
                gpuWeightTable[i] = static_cast<int32_t>(
                    std::lround((std::max)(0.0, (std::min)(4.0, wv)) * kWeightScale));
            }
        } else {
            const int tableW = spanX + 2 * k;
            const int tableH = spanZ + 2 * k;
            const int tableX0 = ax0 - k;
            const int tableZ0 = az0 - k;
            const long long tableCells = static_cast<long long>(tableW) * tableH;
            const long long kMaxDenseWeightCells = 64LL * 1000 * 1000;   // 256MB int32 上限
            if (tableCells > kMaxDenseWeightCells) {
                strictGpuFail(opt, "加权环形规划的逐区块权重表过大（" + std::to_string(tableCells) +
                                       " 格 > 64M）；请提供 AfkWeightGrid 粗网格（GUI 默认提供），"
                                       "否则无法在 GPU 上精确复现 CPU 加权粗扫/精修；已中止");
                return false;
            }
            gpuWeightStep = 16;
            gpuWeightOX = tableX0;
            gpuWeightOZ = tableZ0;
            gpuWeightW = tableW;
            gpuWeightH = tableH;
            gpuWeightTable.assign(static_cast<size_t>(tableCells), kWeightScale);
            const auto chunkWeightAt = [&](int cx, int cz) -> int32_t {
                const double wv = opt.weightAt(cx * 16 + 8, cz * 16 + 8);
                return static_cast<int32_t>(
                    std::lround((std::max)(0.0, (std::min)(4.0, wv)) * kWeightScale));
            };
            const int wordCount = (tableW + 63) / 64;
            std::vector<uint64_t> wbuf(static_cast<size_t>(wordCount), 0);
            std::vector<uint8_t> bbuf;
            if (!haveRowWords) bbuf.assign(static_cast<size_t>(tableW), 0);
            for (int j = 0; j < tableH; ++j) {
                if (cancelRequested(cancel)) return false;
                const int cz = tableZ0 + j;
                int32_t* row = gpuWeightTable.data() + static_cast<size_t>(j) * tableW;
                if (haveRowWords) {
                    opt.rowSlimeWords(cz, tableX0, tableW, wbuf.data());
                    if ((tableW & 63) != 0) wbuf.back() &= (1ULL << (tableW & 63)) - 1ULL;
                    for (int w = 0; w < wordCount; ++w) {
                        uint64_t bits = wbuf[static_cast<size_t>(w)];
                        while (bits != 0) {
                            const int bit = ctz64(bits);
                            bits &= bits - 1;
                            const int i = w * 64 + bit;
                            if (i >= tableW) break;
                            row[i] = chunkWeightAt(tableX0 + i, cz);
                        }
                    }
                } else if (haveRowSlime) {
                    opt.rowSlime(cz, tableX0, tableW, bbuf.data());
                    for (int i = 0; i < tableW; ++i)
                        if (bbuf[static_cast<size_t>(i)] != 0) row[i] = chunkWeightAt(tableX0 + i, cz);
                } else {
                    for (int i = 0; i < tableW; ++i)
                        if (isSlime(tableX0 + i, cz)) row[i] = chunkWeightAt(tableX0 + i, cz);
                }
            }
        }
        gpuWeightsBuilt = true;
        std::fprintf(stderr, "[环形] GPU 加权采样权重表：%dx%d（step=%d，%s）\n", gpuWeightW,
                     gpuWeightH, gpuWeightStep,
                     opt.weightGrid.valid() ? "GUI 群系网格" : "逐区块 weightAt");
        return true;
    };
    if (!opt.seedCandidates.empty()) {
        // 正方形窗口预筛模式：不做随机抽样/粗扫，直接精修这些种子区域
        hits.reserve(opt.seedCandidates.size());
        for (const auto& sc : opt.seedCandidates) {
            if (cancelRequested(cancel)) return none;
            if (sc.first < ax0 || sc.first > ax1 || sc.second < az0 || sc.second > az1) continue;
            hits.push_back(Hit{ 1, sc.first, sc.second });
        }
    } else {
    // v3.15.5（单人农场精确性能研究）：卷积核/反向核只在「真正需要粗扫卷积」的分支里构建。
    //   种子模式（GPU 预筛 / 缓存预筛命中 → seedCandidates）不跑卷积、也不读 kernSum/kernRev，
    //   旧实现无条件在函数入口构建 4 套 (2k+1)²×16×16 环带核（每个约 29.6 万次双精度距离判定），
    //   白付 ~0.5–1.5 ms；这里下沉到卷积分支，零输出变化（生产主路径直接受益）。
    // 1) 核：区块单元（16x16）与环带的交叠格数；按 (R, inner, 子偏移) 缓存
    static std::mutex kernelMutex;
    static std::unordered_map<int64_t, std::vector<int32_t>> kernelCache;
    const int kSubOffsets[4][2] = { { 0, 0 }, { 8, 0 }, { 0, 8 }, { 8, 8 } };
    std::vector<int32_t> kernels[4];
    {
        std::lock_guard<std::mutex> lk(kernelMutex);
        for (int si = 0; si < 4; ++si) {
            if (cancelRequested(cancel)) return none;
            const int64_t key = (static_cast<int64_t>(R) * 1000 + opt.innerRadius) * 100 + si;
            auto it = kernelCache.find(key);
            if (it != kernelCache.end()) {
                kernels[si] = it->second;
                continue;
            }
            std::vector<int32_t> K(static_cast<size_t>(kk) * kk, 0);
            const double R2 = static_cast<double>(R) * R;
            const double r2 = static_cast<double>(opt.innerRadius) * opt.innerRadius;
            const int sx = kSubOffsets[si][0], sz = kSubOffsets[si][1];
            for (int dj = -k; dj <= k; ++dj) {
                if (cancelRequested(cancel)) return none;
                for (int di = -k; di <= k; ++di) {
                    int cnt = 0;
                    for (int bz = 0; bz < 16; ++bz) {
                        for (int bx = 0; bx < 16; ++bx) {
                            // 该格中心相对候选点（候选点在区块内的偏移 sx,sz）的位移
                            const double dx = di * 16.0 + bx - sx + 0.5;
                            const double dz = dj * 16.0 + bz - sz + 0.5;
                            const double d2 = dx * dx + dz * dz;
                            if (d2 <= R2 && d2 >= r2) ++cnt;
                        }
                    }
                    K[static_cast<size_t>(dj + k) * kk + (di + k)] = cnt;
                }
            }
            kernelCache.emplace(key, K);
            kernels[si] = K;
        }
    }
    // 4 套核之和 + 反向副本（粗扫排序用；反向让内层两边都正向连续读，便于向量化）
    std::vector<int32_t> kernSum(static_cast<size_t>(kk) * kk, 0);
    for (int kj = 0; kj < kk * kk; ++kj) {
        int32_t s = 0;
        for (int si = 0; si < 4; ++si) s += kernels[si][static_cast<size_t>(kj)];
        kernSum[static_cast<size_t>(kj)] = s;
    }
    std::vector<int32_t> kernRev(static_cast<size_t>(kk) * kk);
    for (int dj = 0; dj < kk; ++dj)
        for (int di = 0; di < kk; ++di)
            kernRev[static_cast<size_t>(dj) * kk + di] = kernSum[static_cast<size_t>(dj) * kk + (kk - 1 - di)];

    stride = coarseChunkStride((std::max)(spanX, spanZ));
    // v3.5.20：快速模式（scanStride = 0）再套一层「候选点数预算」——大范围自动加步长，
    //   把粗扫候选压到 ~40 万以内（1 格核精修 + 3x3 抛光仍会把这些区域挖出来）。
    //   精确模式（scanStride = 1）不受影响，逐区块全扫。
    if (opt.scanStride == 0) {
        const long long budget = 400000;
        while (static_cast<long long>((spanX + stride - 1) / stride) *
                   static_cast<long long>((spanZ + stride - 1) / stride) > budget)
            ++stride;
    }
    if (opt.scanStride > 0) stride = opt.scanStride;   // v3.5.17：精确模式 = 1（逐区块）
    if (const char* se = std::getenv("SLIME_RING_STRIDE")) {
        const int v = std::atoi(se);
        if (v > 0) stride = v;
    }
    const int nX = (spanX + stride - 1) / stride;
    const int nZ = (spanZ + stride - 1) / stride;
    if (nX <= 0 || nZ <= 0) return none;
    const int ow = spanX + 2 * k;
    // 每带目标 ≈ 24MB（occ 1B + 权重 2B ⇒ 每格 3B），并对齐到 stride 的整数倍
    int bandRows = static_cast<int>((24LL << 20) / (static_cast<long long>(ow) * 3LL));
    bandRows = (std::max)(stride, (std::min)(8192, bandRows));
    bandRows = ((bandRows + stride - 1) / stride) * stride;

    // 列带：每带 sc ≤ 65536 ints（L2 内），同时吃满线程
    const int rowsPerBandCand = bandRows / stride + 1;
    int colBands = (std::max)(1, (std::min)(nX, plannerThreads()));
    {
        const long long maxPerBand = 65536;
        while (colBands < nX && static_cast<long long>(nX / colBands + 1) * rowsPerBandCand > maxPerBand) ++colBands;
        colBands = (std::min)(colBands, nX);
    }
    const int colW = (nX + colBands - 1) / colBands;
    const int colCount = (nX + colW - 1) / colW;

    // v3.5.17：超大范围（>2 亿区块）走「等距抽样」—— 每个样本直接算 (2k+1)^2 区块窗口的核分，
    //   不铺占用图 ⇒ 内存与耗时都有界；随后仍走同一套 1 格核精修 + 抛光。精确模式（scanStride=1）不抽样。
    // v3.5.29：抽样阈值降到 2000 万区块 —— 再大时命中表会到 GB 级（内存有界优先）
    // v3.16.x: GPU 直接按采样中心算覆盖分数；不建整图，天然支持超大范围。
    const auto gpuScoreCenters = [&](const std::vector<std::pair<int, int>>& centers,
                                     std::vector<Hit>& all) -> bool {
        if (centers.empty() || opt.gpuScan == nullptr) return false;
        // 历史行为：非严格 GPU 模式下缓存位图可用时走 CPU（读缓存更便宜）。
        // 严格模式禁止缓存兜底：sampleRingScores 直接按种子判定，不需要位图缓存。
        if (!opt.gpuRequired && opt.cache != nullptr) return false;
        std::vector<int32_t> flat;
        flat.reserve(centers.size() * 2);
        for (const auto& c : centers) {
            flat.push_back(c.first);
            flat.push_back(c.second);
        }
        slime::SampleRingRequest req;
        req.version = opt.version;
        req.worldSeed = opt.worldSeed;
        req.centers = flat.data();
        req.count = static_cast<int>(centers.size());
        req.k = k;
        req.kk = kk;
        req.kernel = kernSum.data();
        std::vector<int32_t> scores;
        std::string gerr;
        const auto gt0 = std::chrono::steady_clock::now();
        bool gpuOk = false;
        {
            GpuBusyScope busy(opt);
            gpuOk = opt.gpuScan->sampleRingScores(req, scores, &gerr);
        }
        if (gpuOk && scores.size() != centers.size()) {
            gpuOk = false;
            gerr = "GPU 采样输出数量不符（期望 " + std::to_string(centers.size()) + "，实际 " +
                   std::to_string(scores.size()) + "）";
        }
        if (!gpuOk) {
            if (opt.gpuActivity) opt.gpuActivity->failures.fetch_add(1, std::memory_order_relaxed);
            const std::string why = gerr.empty() ? "内核返回失败" : gerr;
            if (opt.gpuRequired) {
                strictGpuFail(opt, "环形采样 GPU sampleRingScores 失败：" + why);
                return false;
            }
            std::fprintf(stderr, "[环形] GPU 采样打分失败，回退 CPU：%s\n", why.c_str());
            return false;
        }
        if (opt.gpuActivity) opt.gpuActivity->recordSampleOk();
        all.reserve(centers.size());
        for (size_t i = 0; i < centers.size(); ++i) {
            if (scores[i] > 0)
                all.push_back(Hit{ scores[i], centers[i].first, centers[i].second });
        }
        std::fprintf(stderr, "[环形] GPU 采样打分：%zu 个中心，命中 %zu，%.1f ms\n", centers.size(),
                     all.size(),
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - gt0).count());
        return true;
    };

    const bool useSampling = (opt.scanStride != 1) && (totalCells > 20LL * 1000 * 1000);

    if (useSampling) {
        const long long target = 400000;   // 目标样本数
        int ss = 1;
        while ((static_cast<long long>(spanX) / ss) * (static_cast<long long>(spanZ) / ss) > target) ++ss;
        const int nx = spanX / ss, nz = spanZ / ss;
        std::fprintf(stderr, "[环形] 超大范围抽样：%dx%d 区块，样本 %dx%d（步长 %d）\n", spanX, spanZ, nx, nz, ss);
        std::vector<Hit> all;
        all.reserve(static_cast<size_t>(nx) * nz);
        std::vector<std::pair<int, int>> sampleCenters;
        sampleCenters.reserve(static_cast<size_t>(nx) * static_cast<size_t>(nz));
        for (int j = 0; j < nz; ++j) {
            const int cz = az0 + j * ss;
            for (int i = 0; i < nx; ++i) sampleCenters.emplace_back(ax0 + i * ss, cz);
        }
        if (gpuScoreCenters(sampleCenters, all)) {
            // GPU 已完成全部采样打分
        } else if (opt.gpuRequired) {
            // 严格 GPU：gpuScoreCenters 已写入 gpuError；绝不走下面的 CPU 抽样。
            return none;
        } else if (opt.version == Version::Bedrock && ss <= 16) {
            // v3.16.x CPU（Bedrock）：按采样行整行扫描一次，nx 个中心共享同 17 行位图，
            //   避免每个中心/每行重复调用 MT19937 批量扫描（长行扫描也更容易吃满 AVX2）。
            const int rowW = (nx - 1) * ss + kk;
            const int rowStart = ax0 - k;
#pragma omp parallel for schedule(dynamic, 1) num_threads(nThreads)
            for (int j = 0; j < nz; ++j) {
                if (cancel && cancel->load(std::memory_order_relaxed)) continue;
                const int cz = az0 + j * ss;
                std::vector<int64_t> scores(static_cast<size_t>(nx), 0);
                std::vector<uint8_t> rowBits(static_cast<size_t>(rowW), 0);
                for (int dj = -k; dj <= k; ++dj) {
                    fastmt::bedrockSlimeScan(static_cast<int32_t>(rowStart),
                                             static_cast<int32_t>(cz + dj), rowW, rowBits.data(), false);
                    const int32_t* __restrict krow =
                        kernSum.data() + static_cast<size_t>(dj + k) * kk;
                    for (int i = 0; i < nx; ++i) {
                        const int rb = i * ss;
                        int64_t s = scores[static_cast<size_t>(i)];
                        for (int di = 0; di < kk; ++di) {
                            const int32_t w = krow[di];
                            if (w && rowBits[static_cast<size_t>(rb + di)]) s += w;
                        }
                        scores[static_cast<size_t>(i)] = s;
                    }
                }
                std::vector<Hit> local;
                local.reserve(static_cast<size_t>(nx));
                for (int i = 0; i < nx; ++i) {
                    if (scores[static_cast<size_t>(i)] > 0) {
                        local.push_back(Hit{ scores[static_cast<size_t>(i)], ax0 + i * ss, cz });
                    }
                }
#pragma omp critical
                all.insert(all.end(), local.begin(), local.end());
            }
        } else if (opt.version == Version::Bedrock) {
            std::vector<int64_t> batchScores;
            scoreBedrockCentersBatch(sampleCenters, k, kernSum.data(), batchScores);
            for (size_t i = 0; i < batchScores.size(); ++i) {
                if (batchScores[i] > 0) all.push_back(Hit{ batchScores[i], sampleCenters[i].first, sampleCenters[i].second });
            }
        } else
#pragma omp parallel for schedule(dynamic, 1) num_threads(nThreads)
        for (int j = 0; j < nz; ++j) {
            if (cancel && cancel->load(std::memory_order_relaxed)) continue;
            std::vector<Hit> local;
            local.reserve(static_cast<size_t>(nx));
            const int cz = az0 + j * ss;
            for (int i = 0; i < nx; ++i) {
                if ((i & 63) == 0 && cancelRequested(cancel)) break;   // 每 64 个样本检查一次
                const int cx = ax0 + i * ss;
                int64_t score = 0;
                for (int dj = -k; dj <= k; ++dj) {
                    const int32_t* __restrict krow = kernSum.data() + static_cast<size_t>(dj + k) * kk;
                    for (int di = -k; di <= k; ++di) {
                        const int32_t w = krow[di + k];
                        if (w && isSlime(cx + di, cz + dj)) score += w;
                    }
                }
                if (score > 0) local.push_back(Hit{ score, cx, cz });
            }
#pragma omp critical
            all.insert(all.end(), local.begin(), local.end());
        }
        if (cancel && cancel->load(std::memory_order_relaxed)) return none;
        hits.swap(all);
        std::fprintf(stderr, "[环形] 抽样粗扫：候选 %zu（%.1f ms）\n", hits.size(),
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - stageT0).count());
    } else if (opt.scatterSamples > 0) {
        // v3.15.x（UX：撒点抽取随机化）：真随机撒点 —— 每次运行用不同随机种子在范围内
        //   均匀撒 scatterSamples 个区块中心，按环带覆盖核打分；后续精修/挑选流程不变。
        //   （旧行为是等距网格粗扫，所以同一输入永远返回同一结果，没有“抽样感”。）
        const long long cells = static_cast<long long>(spanX) * static_cast<long long>(spanZ);
        long long want = static_cast<long long>(opt.scatterSamples);
        want = (std::max)(1LL, (std::min)(want, cells));
        const uint64_t seedUsed =
            opt.scatterSeed != 0
                ? opt.scatterSeed
                : static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
        std::mt19937_64 rng(seedUsed);
        std::uniform_int_distribution<int> distX(ax0, ax1);
        std::uniform_int_distribution<int> distZ(az0, az1);
        std::vector<std::pair<int, int>> centers;
        centers.reserve(static_cast<size_t>(want));
        {
            std::unordered_set<int64_t> seen;
            seen.reserve(static_cast<size_t>((std::min)(want * 2, cells)));
            int guard = 0;
            const int guardMax = static_cast<int>((std::min)(want * 8 + 1000, 20000000LL));
            while (static_cast<long long>(centers.size()) < want && guard < guardMax) {
                ++guard;
                const int cx = distX(rng), cz = distZ(rng);
                const int64_t key = (static_cast<int64_t>(cx) << 32) ^ static_cast<uint32_t>(cz);
                if (!seen.insert(key).second) continue;
                centers.emplace_back(cx, cz);
                if ((centers.size() & 4095u) == 0 && cancelRequested(cancel)) return none;
            }
        }
        if (cancelRequested(cancel)) return none;
        std::vector<Hit> all;
        all.reserve(centers.size());
        if (gpuScoreCenters(centers, all)) {
            // GPU 已完成全部采样打分
        } else if (opt.gpuRequired) {
            return none;
        } else if (opt.version == Version::Bedrock) {
            std::vector<int64_t> batchScores;
            scoreBedrockCentersBatch(centers, k, kernSum.data(), batchScores);
            all.reserve(centers.size());
            for (size_t i = 0; i < batchScores.size(); ++i) {
                if (batchScores[i] > 0) all.push_back(Hit{ batchScores[i], centers[i].first, centers[i].second });
            }
        } else {
#pragma omp parallel
        {
            std::vector<Hit> local;
            local.reserve(static_cast<size_t>(centers.size() / static_cast<size_t>(nThreads) + 1));
#pragma omp for schedule(static)
            for (int idx = 0; idx < static_cast<int>(centers.size()); ++idx) {
                if ((idx & 1023) == 0 && cancelRequested(cancel)) continue;
                const int cx = centers[static_cast<size_t>(idx)].first;
                const int cz = centers[static_cast<size_t>(idx)].second;
                int64_t score = 0;
                for (int dj = -k; dj <= k; ++dj) {
                    const int32_t* __restrict krow = kernSum.data() + static_cast<size_t>(dj + k) * kk;
                    for (int di = -k; di <= k; ++di) {
                        const int32_t w = krow[di + k];
                        if (w && isSlime(cx + di, cz + dj)) score += w;
                    }
                }
                if (score > 0) local.push_back(Hit{ score, cx, cz });
            }
#pragma omp critical
            all.insert(all.end(), local.begin(), local.end());
        }
        }
        if (cancel && cancel->load(std::memory_order_relaxed)) return none;
        hits.swap(all);
        std::fprintf(stderr, "[环形] 随机撒点：%lld 个（种子 %llu），命中 %zu（%.1f ms）\n", want,
                     static_cast<unsigned long long>(seedUsed), hits.size(),
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - stageT0).count());
    } else if (opt.gpuRequired) {
        // v3.19.0（strict-backend）：严格 GPU 模式下的“流式/精确粗扫”（无预筛种子、非抽样/撒点）。
        //   CPU 散射卷积的每个锚点 (ax0+i*stride, az0+j*stride) 分数 =
        //     Σ_{史莱姆区块 (cx,cz)} kernSum[(cx-anchorX)+k][(cz-anchorZ)+k] * 1
        //   这与 GPU sampleRingScores(centers=锚点, kernel=kernSum) 的定义逐项相同（非加权），
        //   因此可直接由 GPU 批量算全部锚点，再按 CPU 同样的全序保留全局 top-M 命中。
        // v3.19.0（strict-ring-weighted）：加权粗扫同样由 GPU 完成 ——
        //   CPU 散射的锚点分数 = Σ_{史莱姆区块} kernSum * wm，wm = round(clamp(weightAt(cx*16+8,
        //   cz*16+8),0,4)*1000)（逐区块）。把权重做成 int32 千分比表：
        //     * GUI 默认：AfkWeightGrid（粗粒度群系网格，stepBlocks=gs）→ 与 weightAt 的
        //       floorDiv(bx,gs) 映射逐值一致，表很小（与范围无关）；
        //     * 其它调用方：按 weightAt 铺逐区块表（仅对史莱姆区块调用，与 CPU emitChunk 一致）。
        //   然后 sample_ring_scores_weighted 用与 CPU 相同的 +0.5 方块中心 kernSum 逐项累加，
        //   与 CPU 散射的 int32 sc 逐值一致（整数加法顺序无关）。
        if (weighted && !ensureGpuWeights()) return none;
        // 与 CPU 流式分支相同的 Mplan 公式（非种子模式下 M 只由输入参数决定）。
        size_t Mplan = (static_cast<long long>(spanX) * spanZ <= 40000LL) ? 200 : 48;
        Mplan = (std::max)(Mplan, static_cast<size_t>((std::min)(4000, opt.topN * 8)));
        if (opt.minCoverage > 0.0) Mplan = (std::max)(Mplan, static_cast<size_t>(256));
        Mplan = (std::min)(Mplan, static_cast<size_t>(4000));
        const long long anchorTotal = static_cast<long long>(nX) * static_cast<long long>(nZ);
        const long long batchSize = 262144;   // 每批 26 万中心：center 2MB + score 1MB
        std::vector<Hit> heap;
        heap.reserve(Mplan);
        std::vector<std::pair<int, int>> batchCenters;
        std::vector<int32_t> flat;
        {
            GpuBusyScope busy(opt);
            for (long long base = 0; base < anchorTotal; base += batchSize) {
                if (cancelRequested(cancel)) return none;
                const long long cnt = (std::min)(batchSize, anchorTotal - base);
                batchCenters.clear();
                batchCenters.reserve(static_cast<size_t>(cnt));
                for (long long t = 0; t < cnt; ++t) {
                    const long long a = base + t;
                    const int ix = static_cast<int>(a % nX);
                    const int iz = static_cast<int>(a / nX);
                    batchCenters.emplace_back(ax0 + ix * stride, az0 + iz * stride);
                }
                flat.resize(batchCenters.size() * 2);
                for (size_t t = 0; t < batchCenters.size(); ++t) {
                    flat[2 * t] = batchCenters[t].first;
                    flat[2 * t + 1] = batchCenters[t].second;
                }
                std::vector<int32_t> scores;
                std::string gerr;
                bool ok = false;
                if (weighted) {
                    slime::WeightedSampleRingRequest wreq;
                    wreq.version = opt.version;
                    wreq.worldSeed = opt.worldSeed;
                    wreq.centers = flat.data();
                    wreq.count = static_cast<int>(cnt);
                    wreq.k = k;
                    wreq.kk = kk;
                    wreq.kernel = kernSum.data();
                    wreq.weightMilli = gpuWeightTable.data();
                    wreq.weightStepBlocks = gpuWeightStep;
                    wreq.weightOriginGX = gpuWeightOX;
                    wreq.weightOriginGZ = gpuWeightOZ;
                    wreq.weightW = gpuWeightW;
                    wreq.weightH = gpuWeightH;
                    wreq.defaultWeightMilli = kWeightScale;
                    std::vector<int32_t> outBlocks, outWsum;
                    ok = opt.gpuScan->sampleRingScoresWeighted(wreq, outBlocks, outWsum, &gerr);
                    if (ok && (outWsum.size() != static_cast<size_t>(cnt) ||
                               outBlocks.size() != static_cast<size_t>(cnt))) {
                        ok = false;
                        gerr = "GPU 加权采样输出数量不符（期望 " + std::to_string(cnt) + "，实际 blocks=" +
                               std::to_string(outBlocks.size()) + " wsum=" +
                               std::to_string(outWsum.size()) + "）";
                    }
                    if (ok) scores.swap(outWsum);
                } else {
                    slime::SampleRingRequest req;
                    req.version = opt.version;
                    req.worldSeed = opt.worldSeed;
                    req.centers = flat.data();
                    req.count = static_cast<int>(cnt);
                    req.k = k;
                    req.kk = kk;
                    req.kernel = kernSum.data();
                    ok = opt.gpuScan->sampleRingScores(req, scores, &gerr);
                }
                if (ok && scores.size() != static_cast<size_t>(cnt)) {
                    ok = false;
                    gerr = "GPU 采样输出数量不符（期望 " + std::to_string(cnt) + "，实际 " +
                           std::to_string(scores.size()) + "）";
                }
                if (!ok) {
                    if (opt.gpuActivity) opt.gpuActivity->failures.fetch_add(1, std::memory_order_relaxed);
                    strictGpuFail(opt,
                                  std::string(weighted ? "环形大范围加权粗扫 GPU sampleRingScoresWeighted 失败："
                                                       : "环形大范围粗扫 GPU sampleRingScores 失败：") +
                                      (gerr.empty() ? std::string("内核返回失败") : gerr));
                    return none;
                }
                if (opt.gpuActivity) opt.gpuActivity->recordSampleOk();
                for (long long t = 0; t < cnt; ++t) {
                    if (scores[static_cast<size_t>(t)] <= 0) continue;
                    const Hit h{ scores[static_cast<size_t>(t)], batchCenters[static_cast<size_t>(t)].first,
                                 batchCenters[static_cast<size_t>(t)].second };
                    if (heap.size() < Mplan) {
                        heap.push_back(h);
                        if (heap.size() == Mplan) std::make_heap(heap.begin(), heap.end(), hitBetter);
                    } else if (hitBetter(h, heap.front())) {
                        std::pop_heap(heap.begin(), heap.end(), hitBetter);
                        heap.back() = h;
                        std::push_heap(heap.begin(), heap.end(), hitBetter);
                    }
                }
            }
        }
        if (cancelRequested(cancel)) return none;
        hits.assign(heap.begin(), heap.end());
        std::fprintf(stderr,
                     "[环形] GPU 粗扫（%s）：锚点 %lld（步长 %d），候选 %zu（%.1f ms）\n",
                     weighted ? "sampleRingScoresWeighted" : "sampleRingScores", anchorTotal, stride,
                     hits.size(),
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - stageT0).count());
    } else {
    // v3.15.5（单人农场 CPU 精确性能研究）：列带入桶边界 LUT。
    //   行内列号 i 与区块坐标的关系：cx = ax0 - k + i，于是
    //     b0 = clamp((cx - k - ax0) / bucketQ) = clamp((i - 2k) / bucketQ)
    //     b1 = clamp((cx + k - ax0) / bucketQ) = clamp(i / bucketQ)
    //   （i - 2k 为负时 C++ 截断除法结果 ≤ 0，clamp 到 0 —— 与旧实现的 clamp 逐值相同）。
    //   每个史莱姆区块 2 次运行期除数整数除法（硬件 idiv）由此变成 2 次 LUT 读。
    const int bucketQ = stride * colW;   // 每个列带覆盖的区块 x 宽度
    // v3.15.5：运行期除数（stride）的精确快除法 —— 占用/散射阶段的对齐余数用它，
    //   避免每区块/每入桶条目 2~4 次硬件 idiv（见 FastDiv 说明）。
    const FastDiv fastDiv(stride);
    // 对齐余数随入桶条目携带（int8）⇒ stride ≤ 127 才走该快路径；更大 stride（仅诊断覆盖）走旧公式。
    const bool fastAlign = stride > 1 && stride <= 127;
    std::vector<int32_t> bucketLoLut(static_cast<size_t>(ow));
    std::vector<int32_t> bucketHiLut(static_cast<size_t>(ow));
    for (int i = 0; i < ow; ++i) {
        const int v = i - 2 * k;
        bucketLoLut[static_cast<size_t>(i)] = v <= 0 ? 0 : (std::min)(colCount - 1, v / bucketQ);
        bucketHiLut[static_cast<size_t>(i)] = (std::min)(colCount - 1, i / bucketQ);
    }
    // v3.15.5（单人农场 CPU 精确性能研究）：粗扫「局部 top-M 最大堆」的目标数量 M。
    //   与下方精修前的 M 公式相同（非种子模式下不依赖 hits.size()）。全局 top-M 必定来自
    //   各（z 带, 列带）分段局部 top-M：若某命中不在本段前 M 名，本段已有 M 个按全序更优的
    //   命中，它不可能进全局前 M。因此分段只保留 top-M 不改变后续精修/排序结果。
    size_t Mplan = (static_cast<long long>(spanX) * spanZ <= 40000LL) ? 200 : 48;
    Mplan = (std::max)(Mplan, static_cast<size_t>((std::min)(4000, opt.topN * 8)));
    if (opt.minCoverage > 0.0) Mplan = (std::max)(Mplan, static_cast<size_t>(256));
    Mplan = (std::min)(Mplan, static_cast<size_t>(4000));
    for (int bz0 = az0; bz0 <= az1; bz0 += bandRows) {
        if (cancel && cancel->load(std::memory_order_relaxed)) return none;
        const int bz1 = (std::min)(az1, bz0 + bandRows - 1);
        const int oz0 = bz0 - k;
        const int oh = (bz1 - bz0 + 1) + 2 * k;
        // 2a) 占用 + 权重（按 32 行分带并行），同时按线程直接分列带桶
        // v3.15.5（单人农场精确性能研究）：桶改为在占用阶段「按线程直接生成」。
        //   旧实现：占用并行结束后**串行**合并 stripChunks，对每个史莱姆区块做 2 次运行期除数
        //   的整数除法（⇒ 硬件 idiv）再 push 到全局桶。1000²/2000² 档分别约 10.4 万 / 40.7 万
        //   个史莱姆区块 ⇒ 该串行阶段实测占 plan 的 10%+。现在除法（改成 LUT）与入桶一起摊到
        //   occThreads 个线程。
        //   每个（线程, 列带）桶是独立对象、不存在并发写；占用阶段的 OpenMP 隐式屏障保证
        //   散射阶段能看到全部桶。归桶公式（b0/b1）与原实现逐值相同，散射内部仍做同样的
        //   边界过滤 ⇒ 累加到 sc 的项与旧实现完全一致（只是整数加法次序不同；int32 累加
        //   无溢出、整数加法可交换结合 ⇒ 结果逐位一致）。
        const int strips = (oh + 31) / 32;
        const bool doParallel = oh >= 64;
        const int occThreads = doParallel ? nThreads : 1;
        std::vector<std::vector<BucketEntry>> threadBuckets(
            static_cast<size_t>(occThreads) * static_cast<size_t>(colCount));
        const int wordCount = (ow + 63) / 64;
        const int rowWordsTailBits = ow & 63;
        const uint64_t rowWordsTailMask = rowWordsTailBits == 0 ? ~0ULL : ((1ULL << rowWordsTailBits) - 1ULL);
#pragma omp parallel for schedule(static) num_threads(occThreads) if (doParallel)
        for (int s = 0; s < (doParallel ? strips : 1); ++s) {
            if (cancel && cancel->load(std::memory_order_relaxed)) continue;
#ifdef _OPENMP
            const int tid = doParallel ? omp_get_thread_num() : 0;
#else
            const int tid = 0;
#endif
            const int j0 = (doParallel ? s * 32 : 0);
            const int j1 = (doParallel ? (std::min)(oh - 1, j0 + 31) : oh - 1);
            std::vector<uint8_t> rowBuf;
            if (!haveRowWords && haveRowSlime) rowBuf.assign(static_cast<size_t>(ow), 0);
            std::vector<uint64_t> rowWords(static_cast<size_t>(wordCount), 0);
            std::vector<BucketEntry>* myBuckets =
                threadBuckets.data() + static_cast<size_t>(tid) * static_cast<size_t>(colCount);
            // 单个史莱姆区块的「权重 + 入桶」负载。
            const auto emitChunk = [&](int i, int j, int cz) {
                const int cx = ax0 - k + i;
                int32_t wm = kWeightScale;
                if (weighted) {
                    const double wv = opt.weightAt(cx * 16 + 8, cz * 16 + 8);
                    wm = static_cast<int32_t>(
                        std::lround((std::max)(0.0, (std::min)(4.0, wv)) * kWeightScale));
                    if (wm == 0) return;   // 旧实现入桶后在散射时跳过；提前跳过等价（无任何累加）
                }
                const int32_t b0 = bucketLoLut[static_cast<size_t>(i)];
                const int32_t b1 = bucketHiLut[static_cast<size_t>(i)];
                // 对齐余数：mx = (cx - ax0) mod stride = (i - k) mod stride；
                //           mz = (cz - bz0) mod stride = (j - k) mod stride。
                const int8_t mx =
                    fastAlign ? static_cast<int8_t>(fastDiv.floorMod(i - k)) : static_cast<int8_t>(0);
                const int8_t mz =
                    fastAlign ? static_cast<int8_t>(fastDiv.floorMod(j - k)) : static_cast<int8_t>(0);
                const BucketEntry e{ cx, cz, static_cast<int16_t>(wm), mx, mz };
                for (int b2 = b0; b2 <= b1; ++b2) myBuckets[b2].push_back(e);
            };
            for (int j = j0; j <= j1; ++j) {
                if (cancelRequested(cancel)) break;
                const int cz = oz0 + j;
                if (haveRowWords) {
                    opt.rowSlimeWords(cz, ax0 - k, ow, rowWords.data());
                    // 尾字高位清零（回调契约已保证，这里再兜底一次，避免越界列号）。
                    if (rowWordsTailBits != 0 && wordCount > 0)
                        rowWords[static_cast<size_t>(wordCount - 1)] &= rowWordsTailMask;
                    for (int w = 0; w < wordCount; ++w) {
                        if ((w & 15) == 0 && cancelRequested(cancel)) break;
                        uint64_t bits = rowWords[static_cast<size_t>(w)];
                        while (bits != 0) {
                            const int bit = ctz64(bits);
                            bits &= bits - 1;
                            const int i = w * 64 + bit;
                            if (i >= ow) break;   // 兜底（正常不会出现）
                            emitChunk(i, j, cz);
                        }
                    }
                } else if (haveRowSlime) {
                    opt.rowSlime(cz, ax0 - k, ow, rowBuf.data());
                    for (int i = 0; i < ow; ++i) {
                        if ((i & 1023) == 0 && cancelRequested(cancel)) break;   // 超宽行按 1024 格检查
                        if (rowBuf[static_cast<size_t>(i)] != 0) emitChunk(i, j, cz);
                    }
                } else {
                    const int cxBaseRow = ax0 - k;
                    for (int i = 0; i < ow; ++i) {
                        if ((i & 1023) == 0 && cancelRequested(cancel)) break;
                        if (isSlime(cxBaseRow + i, cz)) emitChunk(i, j, cz);
                    }
                }
            }
        }
        if (cancel && cancel->load(std::memory_order_relaxed)) return none;
        // 2c) 散射（按列带并行）
        std::vector<std::vector<Hit>> bandHits(static_cast<size_t>(colCount));
#pragma omp parallel for schedule(dynamic, 1) num_threads(nThreads)
        for (int b = 0; b < colCount; ++b) {
            if (cancelRequested(cancel)) continue;
            const int jx0 = b * colW;
            const int jx1 = (std::min)(nX, jx0 + colW) - 1;
            if (jx0 > jx1) continue;
            const int bnX = jx1 - jx0 + 1;
            const int bnZ = (bz1 - bz0) / stride + 1;
            std::vector<int32_t> sc(static_cast<size_t>(bnX) * bnZ, 0);
            const int cxBase = ax0 + jx0 * stride;
            const int cxMax = ax0 + jx1 * stride;
            if (stride == 1) {
                unsigned chunkGuard = 0;
                for (int tb = 0; tb < occThreads && !cancelRequested(cancel); ++tb) {
                    const std::vector<BucketEntry>& bucketList =
                        threadBuckets[static_cast<size_t>(tb) * static_cast<size_t>(colCount) +
                                      static_cast<size_t>(b)];
                for (const auto& sk : bucketList) {
                    // OpenMP 循环内不能 return：按每 16 个区块检查一次，置本地标志后 break。
                    if ((++chunkGuard & 15u) == 0 && cancelRequested(cancel)) break;
                    const int scx = sk.cx, scz = sk.cz;
                    if (scx + k < cxBase || scx - k > cxMax) continue;
                    if (scz + k < bz0 || scz - k > bz1) continue;
                    const int32_t wm = sk.wm;
                    const int dj0 = (std::max)(-k, scz - bz1);
                    const int dj1 = (std::min)(k, scz - bz0);
                    const int di0 = (std::max)(-k, scx - cxMax);
                    const int di1 = (std::min)(k, scx - cxBase);
                    if (di0 > di1) continue;
                    for (int dj = dj0; dj <= dj1; ++dj) {
                        const int jz = scz - dj - bz0;
                        const int n = di1 - di0 + 1;
                        int32_t* __restrict dst = sc.data() + static_cast<size_t>(jz) * bnX + (scx - di1 - cxBase);
                        const int32_t* __restrict kp =
                            kernRev.data() + static_cast<size_t>(dj + k) * kk + (k - di1);
                        // v3.5.19：提示编译器向量化（int32 x4/8）；尾部由编译器处理
for (int t = 0; t < n; ++t) dst[t] += kp[t] * wm;
                    }
                }
                }
            } else {
                // v3.15.4（CPU 规划性能研究）：只遍历「落在粗扫网格上」的核偏移。
                //   旧实现对每个史莱姆区块把 (2k+1)² 个 (di,dj) 全扫一遍，再对每个偏移做
                //   %stride 与边界检查；实际只有约 (2k+1)/stride 个偏移会命中。这里用同余
                //   直接定位对齐偏移，内层不再有取模/边界分支。
                //   数学上累加的项与旧实现完全一致（仅整数加法次序不同；int32 累加可交换
                //   结合且无溢出 ⇒ 逐位一致），证明与差分测试见
                //   docs/research/3.15.4/cpu_single_farm_perf.md。
                unsigned chunkGuard = 0;
                for (int tb = 0; tb < occThreads && !cancelRequested(cancel); ++tb) {
                    const std::vector<BucketEntry>& bucketList =
                        threadBuckets[static_cast<size_t>(tb) * static_cast<size_t>(colCount) +
                                      static_cast<size_t>(b)];
                for (const auto& sk : bucketList) {
                    // OpenMP 循环内不能 return：按每 16 个区块检查一次，置本地标志后 break。
                    if ((++chunkGuard & 15u) == 0 && cancelRequested(cancel)) break;
                    const int scx = sk.cx, scz = sk.cz;
                    if (scx + k < cxBase || scx - k > cxMax) continue;
                    if (scz + k < bz0 || scz - k > bz1) continue;
                    const int32_t wm = sk.wm;
                    // z：dz = scz - dj，要求落在本带、且 (dz - bz0) ≡ 0 (mod stride)。
                    const int djLo = (std::max)(-k, scz - bz1);
                    const int djHi = (std::min)(k, scz - bz0);
                    // x：dx = scx - di，要求落在本列带、且 (dx - ax0) ≡ 0 (mod stride)。
                    const int diLo = (std::max)(-k, scx - cxMax);
                    const int diHi = (std::min)(k, scx - cxBase);
                    int dj0, di0;
                    if (fastAlign) {
                        // 对齐余数已随条目携带（占用阶段算好 = (cz-bz0)/(cx-ax0) mod stride），
                        //   这里只做一次「小数取模」——比旧的两次运行期 idiv 便宜得多。
                        dj0 = djLo + fastDiv.floorMod(static_cast<int>(sk.mz) - djLo);
                        di0 = diLo + fastDiv.floorMod(static_cast<int>(sk.mx) - diLo);
                    } else {
                        dj0 = djLo + floorMod(floorMod(scz - bz0, stride) - djLo, stride);
                        di0 = diLo + floorMod(floorMod(scx - ax0, stride) - diLo, stride);
                    }
                    if (di0 > diHi) continue;
                    // v3.15.5：内层索引改为「递减计数」——di/dj 每次加 stride 时
                    //   anchor_x = scx-di、anchor_z = scz-dj 恰好减 stride ⇒
                    //   jx=(anchor_x-ax0)/stride、jz=(anchor_z-bz0)/stride 各减 1。
                    //   两个起点都是整除（对齐保证），因此内层不再有硬件 idiv。
                    int jz = fastDiv.floorDiv(scz - dj0 - bz0);
                    int jx = fastDiv.floorDiv(scx - di0 - ax0) - jx0;
                    const int nAligned = fastDiv.floorDiv(diHi - di0) + 1;
                    for (int dj = dj0; dj <= djHi; dj += stride, --jz) {
                        int32_t* __restrict dstRow = sc.data() + static_cast<size_t>(jz) * bnX;
                        const int32_t* __restrict krow = kernSum.data() + static_cast<size_t>(dj + k) * kk;
                        int jxCur = jx;
                        for (int di = di0; di <= diHi; di += stride, --jxCur) {
                            dstRow[jxCur] += krow[di + k] * wm;
                        }
                    }
                }
                }
            }
            // 取消后不再把该列带的中间结果收集进 hits（避免拼出「部分扫描」的候选表）。
            if (cancelRequested(cancel)) continue;
            std::vector<Hit>& bh = bandHits[static_cast<size_t>(b)];
            const size_t localKeep = Mplan;
            if (bh.capacity() < localKeep) bh.reserve(localKeep);
            // v3.15.5：局部 top-M 最大堆（堆顶是当前第 M 名）。最多保留 M 个命中，
            //   避免把 25 万级候选全量拷贝/排序（以及随之而来的大块内存分配/释放）。
            //   堆用「更优」全序做比较器：std::make_heap 的「最大元」= 该序下最差 = 第 M 名。
            for (int jz = 0; jz < bnZ; ++jz) {
                if (cancelRequested(cancel)) break;
                const int cz = bz0 + jz * stride;
                const int32_t* __restrict row = sc.data() + static_cast<size_t>(jz) * bnX;
                for (int jx = 0; jx < bnX; ++jx) {
                    const int32_t v = row[jx];
                    if (v <= 0) continue;
                    const Hit h{ static_cast<int64_t>(v), ax0 + (jx0 + jx) * stride, cz };
                    if (bh.size() < localKeep) {
                        bh.push_back(h);
                        if (bh.size() == localKeep) std::make_heap(bh.begin(), bh.end(), hitBetter);
                    } else if (hitBetter(h, bh.front())) {
                        std::pop_heap(bh.begin(), bh.end(), hitBetter);
                        bh.back() = h;
                        std::push_heap(bh.begin(), bh.end(), hitBetter);
                    }
                }
            }
        }
        if (cancel && cancel->load(std::memory_order_relaxed)) return none;
        for (const auto& bh : bandHits) hits.insert(hits.end(), bh.begin(), bh.end());
        if (cancelRequested(cancel)) return none;
    }
    }   // else：非种子模式（占用 + 散射）
    }   // end seedCandidates empty branch
    if (cancelRequested(cancel)) return none;
    if (hits.empty()) return none;
    std::fprintf(stderr, "[环形] 粗扫阶段：候选 %zu（%.1f ms）\n", hits.size(),
                 std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - stageT0).count());

    // 3) 取前 M 个粗点
    // v3.5.9：小范围多精修几个（质量优先），大范围控制精修数量（速度优先）
    // v3.6.0（用户反馈：目标数量被卡在很小）：精修候选数按目标数量放大，
    //   否则 topN 再大也只能从 48 个粗点里挑，看起来像「最多 4 个」。
    size_t M = (static_cast<long long>(spanX) * spanZ <= 40000LL) ? 200 : 48;
    M = (std::max)(M, static_cast<size_t>((std::min)(4000, opt.topN * 8)));
    if (!opt.seedCandidates.empty()) M = hits.size();   // 种子模式：全部精修
    // v3.6.1（用户反馈：环形最多只出 4 个）：最小覆盖率会把大部分候选筛掉，
    //   阈值 >0 时多精修一批，保证「目标数量」还有得挑。
    if (opt.minCoverage > 0.0) M = (std::max)(M, static_cast<size_t>(256));
    M = (std::min)(M, static_cast<size_t>(4000));
    if (!opt.seedCandidates.empty() && opt.refineAllSeedCandidates)
        M = hits.size();   // H2 research: refine all emitted candidates for beta_max certificate
    const size_t keep = (std::min)(M, hits.size());
    if (cancelRequested(cancel)) return none;
    std::partial_sort(hits.begin(), hits.begin() + keep, hits.end(), hitBetter);
    if (cancelRequested(cancel)) return none;

    // 4) 内核精修：把「区块内 256 个 1 格站位」里的最优解出来
    //    与 measureExact 完全同口径（16x16 子偏移核 = 环带 ∩ 区块单元的整数格数）。
    //    v3.5.16：占位/权重改成「按需取 (2k+1)² 局部窗口」—— 与范围大小无关，流式粗扫也能精修。
    const std::vector<int16_t>& subK = subOffsetKernels(R, opt.innerRadius);
    const std::vector<int16_t>& subKT = subOffsetKernelsT(R, opt.innerRadius);
    if (cancelRequested(cancel)) return none;
    struct ChunkBest {
        int64_t blocks = 0;
        int64_t wsum = 0;
        int chunks = 0;      // v3.5.25：环带内的史莱姆区块数（由窗口直接算）
        double gx = 0.0;     // 覆盖区块重心（决定打平时的取点）
        double gz = 0.0;
        int x = 0, z = 0;
        bool ok = false;
    };
    const auto chunkWeightMilli = [&](int cx, int cz) -> int32_t {
        if (!weighted) return kWeightScale;
        const double wv = opt.weightAt(cx * 16 + 8, cz * 16 + 8);
        return static_cast<int32_t>(std::lround((std::max)(0.0, (std::min)(4.0, wv)) * kWeightScale));
    };
    // v3.19.0（strict-ring-weighted）：GPU 版 refineChunk（256 个子偏移核 × 逐区块加权）。
    //   对每个中心区块：kernel = subOffsetKernels[sidx]（sidx = sz*16+sx，与 CPU subKT 同几何/同数值），
    //   sampleRingScores(Weighted) 一次给出该子偏移的 blocks/wsum；按 CPU 完全相同的最优判据
    //   （crit 降序、d2=|sx-8|+|sz-8| 升序、sidx 升序）选点，再用 isSlime 复算 chunks/centroid。
    //   严格 GPU 模式下替代 CPU refineChunk（含种子模式与抛光）；结果与 CPU 逐字段一致。
    const auto gpuRefineChunks = [&](const std::vector<std::pair<int, int>>& centers,
                                     std::vector<ChunkBest>& out) -> bool {
        const size_t n = centers.size();
        out.assign(n, ChunkBest{});
        if (n == 0) return true;
        if (weighted && !ensureGpuWeights()) return false;
        if (cancelRequested(cancel)) return false;
        std::vector<int32_t> flat(n * 2);
        for (size_t i = 0; i < n; ++i) {
            flat[2 * i] = centers[i].first;
            flat[2 * i + 1] = centers[i].second;
        }
        // subOffsetKernels 为 int16；GPU 采样核接受 int32（每次调用上传一个 sidx 的 kk² 核）。
        const int kk2 = kk * kk;
        std::vector<int32_t> subK32(256 * static_cast<size_t>(kk2));
        for (size_t s = 0; s < 256; ++s)
            for (int off = 0; off < kk2; ++off)
                subK32[s * static_cast<size_t>(kk2) + off] = subK[s * static_cast<size_t>(kk2) + off];
        std::vector<int64_t> bestCrit(n, -1);
        std::vector<int> bestD2(n, 1000);
        std::vector<int64_t> bestBlocks(n, 0), bestWsum(n, 0);
        std::vector<int> bestSx(n, 8), bestSz(n, 8);
        std::vector<int32_t> blocksSc, wsumSc;
        {
            GpuBusyScope busy(opt);
            for (int s = 0; s < 256; ++s) {
                if (cancelRequested(cancel)) return false;
                const int32_t* kptr = subK32.data() + static_cast<size_t>(s) * kk2;
                std::string gerr;
                bool ok = false;
                if (weighted) {
                    slime::WeightedSampleRingRequest wreq;
                    wreq.version = opt.version;
                    wreq.worldSeed = opt.worldSeed;
                    wreq.centers = flat.data();
                    wreq.count = static_cast<int>(n);
                    wreq.k = k;
                    wreq.kk = kk;
                    wreq.kernel = kptr;
                    wreq.weightMilli = gpuWeightTable.data();
                    wreq.weightStepBlocks = gpuWeightStep;
                    wreq.weightOriginGX = gpuWeightOX;
                    wreq.weightOriginGZ = gpuWeightOZ;
                    wreq.weightW = gpuWeightW;
                    wreq.weightH = gpuWeightH;
                    wreq.defaultWeightMilli = kWeightScale;
                    ok = opt.gpuScan->sampleRingScoresWeighted(wreq, blocksSc, wsumSc, &gerr);
                    if (ok && (blocksSc.size() != n || wsumSc.size() != n)) {
                        ok = false;
                        gerr = "GPU 加权精修采样输出数量不符（期望 " + std::to_string(n) + "，实际 blocks=" +
                               std::to_string(blocksSc.size()) + " wsum=" + std::to_string(wsumSc.size()) + "）";
                    }
                } else {
                    slime::SampleRingRequest req;
                    req.version = opt.version;
                    req.worldSeed = opt.worldSeed;
                    req.centers = flat.data();
                    req.count = static_cast<int>(n);
                    req.k = k;
                    req.kk = kk;
                    req.kernel = kptr;
                    ok = opt.gpuScan->sampleRingScores(req, blocksSc, &gerr);
                    if (ok && blocksSc.size() != n) {
                        ok = false;
                        gerr = "GPU 精修采样输出数量不符（期望 " + std::to_string(n) + "，实际 " +
                               std::to_string(blocksSc.size()) + "）";
                    }
                }
                if (!ok) {
                    if (opt.gpuActivity) opt.gpuActivity->failures.fetch_add(1, std::memory_order_relaxed);
                    strictGpuFail(opt,
                                  std::string("环形 1 格精修 GPU 采样失败（") +
                                      (weighted ? "sampleRingScoresWeighted" : "sampleRingScores") + "）：" +
                                      (gerr.empty() ? std::string("内核返回失败") : gerr));
                    return false;
                }
                if (opt.gpuActivity) opt.gpuActivity->recordSampleOk();
                const int sx = s % 16, sz = s / 16;
                const int d2 = std::abs(sx - 8) + std::abs(sz - 8);
                for (size_t i = 0; i < n; ++i) {
                    const int64_t blocks = blocksSc[i];
                    const int64_t wsum = weighted ? static_cast<int64_t>(wsumSc[i]) : 0;
                    const int64_t crit = weighted ? wsum : blocks;
                    if (crit > bestCrit[i] || (crit == bestCrit[i] && d2 < bestD2[i])) {
                        bestCrit[i] = crit;
                        bestD2[i] = d2;
                        bestBlocks[i] = blocks;
                        bestWsum[i] = wsum;
                        bestSx[i] = sx;
                        bestSz[i] = sz;
                    }
                }
            }
        }
        for (size_t i = 0; i < n; ++i) {
            if (cancelRequested(cancel)) return false;
            ChunkBest& cb = out[i];
            if (bestBlocks[i] <= 0) continue;
            const int ccx = centers[i].first, ccz = centers[i].second;
            const int bx = ccx * 16 + bestSx[i], bz = ccz * 16 + bestSz[i];
            // 与 CPU refineChunk 完全相同的 chunks/centroid 公式（截断 /16 + 区块中心距离）。
            int nch = 0;
            double sx2 = 0.0, sz2 = 0.0;
            const int cx0 = (bx - R) / 16, cx1 = (bx + R) / 16;
            const int cz0 = (bz - R) / 16, cz1 = (bz + R) / 16;
            for (int cz = cz0; cz <= cz1; ++cz) {
                const int dj = cz - ccz;
                if (dj < -k || dj > k) continue;
                for (int cx = cx0; cx <= cx1; ++cx) {
                    const int di = cx - ccx;
                    if (di < -k || di > k) continue;
                    if (!isSlime(cx, cz)) continue;
                    const double cxp = static_cast<double>(cx * 16 + 8) - bx;
                    const double czp = static_cast<double>(cz * 16 + 8) - bz;
                    const double dd2 = cxp * cxp + czp * czp;
                    const double rr = static_cast<double>(R);
                    const double ri = static_cast<double>(opt.innerRadius);
                    if (dd2 > rr * rr || dd2 < ri * ri) continue;
                    ++nch;
                    sx2 += cxp;
                    sz2 += czp;
                }
            }
            cb.chunks = nch;
            cb.gx = nch > 0 ? static_cast<double>(bx) + sx2 / nch : static_cast<double>(bx);
            cb.gz = nch > 0 ? static_cast<double>(bz) + sz2 / nch : static_cast<double>(bz);
            cb.blocks = bestBlocks[i];
            cb.wsum = bestWsum[i];
            cb.x = bx;
            cb.z = bz;
            cb.ok = true;
        }
        return true;
    };
    // v3.5.25 诊断：refineChunk 内部三段耗时（SLIME_PROFILE=1 时打印）
    static std::atomic<long long> s_profWin{ 0 }, s_profAcc{ 0 }, s_profPick{ 0 }, s_profN{ 0 };
    const auto refineChunk = [&](int ccx, int ccz, ChunkBest& out) {
        if (cancel && cancel->load(std::memory_order_relaxed)) return false;
        const auto rt0 = std::chrono::steady_clock::now();
        out = ChunkBest{};
        // 每个候选一个检查点；窗口建表/累加内部还有更细的检查。
        if (cancelRequested(cancel)) return false;
        std::vector<uint8_t> winOcc(static_cast<size_t>(kk) * kk, 0);
        int32_t spKoff[1024];
        int32_t spW[1024];
        int nsp = 0;
        // v3.15.5（单人农场 CPU 精确性能研究）：窗口建表 + 稀疏表一次完成。
        //   优先用整行批量判定回调（Java：AVX2 16-lane），比逐区块 isSlime 谓词快数倍；
        //   命中位按 dj/di 升序展开，稀疏表顺序与旧实现完全一致（累加次序无关紧要，
        //   但保持同序便于逐位复核）。权重在展开命中位时顺便算（与旧实现同一函数、同一参数）。
        if (haveRowWords) {
            const int wcount = (kk + 63) / 64;
            std::vector<uint64_t> wbuf(static_cast<size_t>(wcount), 0);
            for (int dj = -k; dj <= k; ++dj) {
                if (cancelRequested(cancel)) return false;
                opt.rowSlimeWords(ccz + dj, ccx - k, kk, wbuf.data());
                const int rowBase = (dj + k) * kk;
                for (int w = 0; w < wcount; ++w) {
                    uint64_t bits = wbuf[static_cast<size_t>(w)];
                    while (bits != 0) {
                        const int bit = ctz64(bits);
                        bits &= bits - 1;
                        const int di = w * 64 + bit;
                        if (di >= kk) break;   // 兜底
                        const int idx = rowBase + di;
                        winOcc[static_cast<size_t>(idx)] = 1;
                        if (nsp < 1024) {
                            spKoff[nsp] = idx;
                            spW[nsp] = weighted ? chunkWeightMilli(ccx - k + di, ccz + dj) : kWeightScale;
                            ++nsp;
                        }
                    }
                }
            }
        } else if (haveRowSlime) {
            std::vector<uint8_t> rowBuf(static_cast<size_t>(kk), 0);
            for (int dj = -k; dj <= k; ++dj) {
                if (cancelRequested(cancel)) return false;
                opt.rowSlime(ccz + dj, ccx - k, kk, rowBuf.data());
                const int rowBase = (dj + k) * kk;
                for (int di = 0; di < kk; ++di) {
                    if (rowBuf[static_cast<size_t>(di)] == 0) continue;
                    const int idx = rowBase + di;
                    winOcc[static_cast<size_t>(idx)] = 1;
                    if (nsp < 1024) {
                        spKoff[nsp] = idx;
                        spW[nsp] = weighted ? chunkWeightMilli(ccx - k + di, ccz + dj) : kWeightScale;
                        ++nsp;
                    }
                }
            }
        } else {
            for (int dj = -k; dj <= k; ++dj) {
                if (cancelRequested(cancel)) return false;
                for (int di = -k; di <= k; ++di) {
                    const int idx = (dj + k) * kk + (di + k);
                    if (!isSlime(ccx + di, ccz + dj)) continue;
                    winOcc[static_cast<size_t>(idx)] = 1;
                    if (nsp < 1024) {
                        spKoff[nsp] = idx;
                        spW[nsp] = weighted ? chunkWeightMilli(ccx + di, ccz + dj) : kWeightScale;
                        ++nsp;
                    }
                }
            }
        }
        // v3.5.25：稀疏表（仅史莱姆格）已在上面建表时一并收集；内层只遍历 ~11% 的格子。
        // v3.5.25：改为「对每个史莱姆格，一次累加 256 个亚格」——核数据连续、命中 L1。
        //   与旧实现逐格求和完全等价（只是循环次序对调），结果逐位一致。
        int32_t accScore[256] = { 0 };
        int32_t accW[256] = { 0 };
        for (int t = 0; t < nsp; ++t) {
            if ((t & 15) == 0 && cancelRequested(cancel)) return false;
            const int16_t* __restrict krow = subKT.data() + static_cast<size_t>(spKoff[t]) * 256;
            if (weighted) {
                const int32_t w = spW[t];
                for (int sidx = 0; sidx < 256; ++sidx) {
                    const int32_t cnt = krow[sidx];
                    accScore[sidx] += cnt;
                    accW[sidx] += cnt * w;
                }
            } else {
                for (int sidx = 0; sidx < 256; ++sidx) accScore[sidx] += krow[sidx];
            }
        }
        const auto rt1 = std::chrono::steady_clock::now();
        int64_t bestCrit = -1;
        int bestD2 = 1000;
        int64_t bestBlocks = 0, bestW = 0;
        int bx = ccx * 16, bz = ccz * 16;
        for (int sz = 0; sz < 16; ++sz) {
            for (int sx = 0; sx < 16; ++sx) {
                const int sidx = sz * 16 + sx;
                const int64_t score = accScore[sidx];
                const int64_t wsum = weighted ? static_cast<int64_t>(accW[sidx]) : 0;
                const int64_t crit = weighted ? wsum : score;
                const int d2 = std::abs(sx - 8) + std::abs(sz - 8);
                if (crit > bestCrit || (crit == bestCrit && d2 < bestD2)) {
                    bestCrit = crit;
                    bestD2 = d2;
                    bestBlocks = score;
                    bestW = wsum;
                    bx = ccx * 16 + sx;
                    bz = ccz * 16 + sz;
                }
            }
        }
        if (slimeProfileEnabled()) {
            const auto rt2 = std::chrono::steady_clock::now();
            s_profWin.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(rt1 - rt0).count());
            s_profAcc.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(rt2 - rt1).count());
            s_profN.fetch_add(1);
        }
        if (bestBlocks <= 0) return false;
        // v3.5.25：槽内统计——用同一个窗口里已算好的占用信息数区块，不再走谓词
        {
            int nch = 0;
            double sx2 = 0.0, sz2 = 0.0;
            const int cx0 = (bx - R) / 16, cx1 = (bx + R) / 16;
            const int cz0 = (bz - R) / 16, cz1 = (bz + R) / 16;
            for (int cz = cz0; cz <= cz1; ++cz) {
                if (cancelRequested(cancel)) return false;
                const int dj = cz - ccz;
                if (dj < -k || dj > k) continue;
                for (int cx = cx0; cx <= cx1; ++cx) {
                    const int di = cx - ccx;
                    if (di < -k || di > k) continue;
                    if (!winOcc[static_cast<size_t>(dj + k) * kk + (di + k)]) continue;
                    // 区块中心到挂机点的距离落在环带内才算覆盖
                    const double cxp = static_cast<double>(cx * 16 + 8) - bx;
                    const double czp = static_cast<double>(cz * 16 + 8) - bz;
                    const double d2 = cxp * cxp + czp * czp;
                    const double rr = static_cast<double>(R);
                    const double ri = static_cast<double>(opt.innerRadius);
                    if (d2 > rr * rr || d2 < ri * ri) continue;
                    ++nch;
                    sx2 += cxp;
                    sz2 += czp;
                }
            }
            out.chunks = nch;
            if (nch > 0) {
                out.gx = static_cast<double>(bx) + sx2 / nch;
                out.gz = static_cast<double>(bz) + sz2 / nch;
            } else {
                out.gx = static_cast<double>(bx);
                out.gz = static_cast<double>(bz);
            }
        }
        out.blocks = bestBlocks;
        out.wsum = bestW;
        out.x = bx;
        out.z = bz;
        out.ok = true;
        return !cancelRequested(cancel);   // 取消后不产出一个「半截」候选
    };
    const auto toCandidate = [&](const ChunkBest& cb) {
        // v3.5.25：用 refineChunk 已算好的区块数与窗口重心，避免再跑一遍逐区块谓词
        AfkCandidate c = makeCandidateKnown(cb.x, cb.z, R, cb.blocks, cb.chunks, cb.gx, cb.gz, opt.innerRadius);
        if (weighted) {
            c.coveredWeight = static_cast<double>(cb.wsum) / kWeightScale;
            c.avgWeight = cb.blocks > 0 ? c.coveredWeight / static_cast<double>(cb.blocks) : 0.0;
        }
        return c;
    };
    std::vector<AfkCandidate> refined;
    refined.resize(keep);
    std::vector<uint8_t> refinedOk(keep, 0);
    if (opt.gpuRequired) {
        // 严格 GPU：精修（种子模式/抽样/流式粗扫的最高频 CPU 覆盖阶段）走 GPU 采样核。
        std::vector<std::pair<int, int>> centers(keep);
        for (size_t i = 0; i < keep; ++i) centers[i] = { hits[i].cx, hits[i].cz };
        std::vector<ChunkBest> cbs;
        if (!gpuRefineChunks(centers, cbs)) return none;
        for (size_t i = 0; i < keep; ++i) {
            if (!cbs[i].ok) continue;
            if (cancelRequested(cancel)) return none;
            refined[i] = toCandidate(cbs[i]);
            refinedOk[i] = 1;
        }
    } else {
#pragma omp parallel for schedule(dynamic, 1) num_threads(nThreads)
    for (int i = 0; i < static_cast<int>(keep); ++i) {
        // OpenMP 循环内不能 return：取消时跳过剩余迭代，并行区结束后统一返回空。
        if (cancelRequested(cancel)) continue;
        ChunkBest cb;
        if (!refineChunk(hits[static_cast<size_t>(i)].cx, hits[static_cast<size_t>(i)].cz, cb)) continue;
        if (cancelRequested(cancel)) continue;
        refined[static_cast<size_t>(i)] = toCandidate(cb);
        refinedOk[static_cast<size_t>(i)] = 1;
    }
    }
    if (cancelRequested(cancel)) return none;
    std::fprintf(stderr, "[环形] 内核精修：%zu 个（%.1f ms）\n", refined.size(),
                 std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - stageT0).count());
    if (cancel && cancel->load(std::memory_order_relaxed)) return none;
    {
        size_t w = 0;
        for (size_t i = 0; i < keep; ++i) {
            if (!refinedOk[i]) continue;
            if (w != i) refined[w] = refined[i];
            ++w;
        }
        refined.resize(w);
    }
    if (refined.empty()) return none;
    // 5) 抛光：前 8 名在 3x3 区块窗口内跑同一套 1 格核精修（口径不变，成本远低于块级精确路径）
    if (cancelRequested(cancel)) return none;
    {
        std::vector<size_t> orderIdx(refined.size());
        for (size_t i = 0; i < orderIdx.size(); ++i) orderIdx[i] = i;
        const auto scoreOf = [](const AfkCandidate& c) {
            return c.coveredWeight > 0.0 ? c.coveredWeight : static_cast<double>(c.coveredBlocks);
        };
        const size_t polishN = (std::min)(refined.size(), static_cast<size_t>(8));
        std::partial_sort(orderIdx.begin(), orderIdx.begin() + polishN, orderIdx.end(),
                          [&](size_t a, size_t b) { return scoreOf(refined[a]) > scoreOf(refined[b]); });
        if (opt.gpuRequired) {
            // 严格 GPU：抛光的 3x3 区块邻域也走同一 GPU 精修（一次批量 256 核扫描）。
            struct NeighborRef {
                size_t owner = 0;
                size_t slot = 0;
            };
            std::vector<std::pair<int, int>> ncenters;
            std::vector<NeighborRef> refs;
            for (size_t oi = 0; oi < polishN; ++oi) {
                const AfkCandidate& base = refined[orderIdx[oi]];
                for (int dz = -1; dz <= 1; ++dz) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int ccx = base.chunkX + dx, ccz = base.chunkZ + dz;
                        if (ccx < opt.area.minX || ccx > opt.area.maxX) continue;
                        if (ccz < opt.area.minZ || ccz > opt.area.maxZ) continue;
                        refs.push_back(NeighborRef{ oi, ncenters.size() });
                        ncenters.emplace_back(ccx, ccz);
                    }
                }
            }
            std::vector<ChunkBest> nbest;
            if (!gpuRefineChunks(ncenters, nbest)) return none;
            for (size_t oi = 0; oi < polishN; ++oi) {
                if (cancelRequested(cancel)) continue;
                AfkCandidate& base = refined[orderIdx[oi]];
                ChunkBest best;
                bool haveBest = false;
                for (const NeighborRef& ref : refs) {
                    if (ref.owner != oi) continue;
                    const ChunkBest& cur = nbest[ref.slot];
                    if (!cur.ok) continue;
                    const int64_t crit = weighted ? cur.wsum : cur.blocks;
                    const int64_t curBestCrit = haveBest ? (weighted ? best.wsum : best.blocks) : -1;
                    if (crit > curBestCrit) {
                        best = cur;
                        haveBest = true;
                    }
                }
                if (!haveBest) continue;
                const AfkCandidate c = toCandidate(best);
                if (scoreOf(c) > scoreOf(base)) base = c;
            }
        } else {
#pragma omp parallel for schedule(dynamic, 1) num_threads(nThreads)
        for (int i = 0; i < static_cast<int>(polishN); ++i) {
            if (cancelRequested(cancel)) continue;
            AfkCandidate& base = refined[orderIdx[static_cast<size_t>(i)]];
            ChunkBest best;
            ChunkBest cur;
            bool aborted = false;
            for (int dz = -1; dz <= 1 && !aborted; ++dz) {
                for (int dx = -1; dx <= 1; ++dx) {
                    if (cancelRequested(cancel)) { aborted = true; break; }
                    const int ccx = base.chunkX + dx, ccz = base.chunkZ + dz;
                    if (ccx < opt.area.minX || ccx > opt.area.maxX) continue;
                    if (ccz < opt.area.minZ || ccz > opt.area.maxZ) continue;
                    if (!refineChunk(ccx, ccz, cur)) {
                        if (cancelRequested(cancel)) { aborted = true; break; }
                        continue;
                    }
                    const int64_t crit = weighted ? cur.wsum : cur.blocks;
                    const int64_t curBestCrit = best.ok ? (weighted ? best.wsum : best.blocks) : -1;
                    if (crit > curBestCrit) best = cur;
                }
            }
            // 取消后不把抛光结果写回 base（整体会在并行区结束后丢弃）。
            if (aborted || cancelRequested(cancel)) continue;
            if (!best.ok) continue;
            const AfkCandidate c = toCandidate(best);
            if (scoreOf(c) > scoreOf(base)) base = c;
        }
        }
    }
    if (cancelRequested(cancel)) return none;
    if (slimeProfileEnabled())
        std::fprintf(stderr, "[剖面] refineChunk 调用 %lld 次：建窗 %.1f ms｜累加 %.1f ms\n",
                     (long long)s_profN.load(), s_profWin.load() / 1e6, s_profAcc.load() / 1e6);
    std::fprintf(stderr, "[环形] 精修阶段：%zu 个候选（%.1f ms）\n", refined.size(),
                 std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - stageT0).count());
    const int strideUsed = stride;
    if (strideUsed > 1) {
        std::fprintf(stderr, "[环形] 大范围模式：%dx%d 区块，粗扫步长 %d 区块，候选 %zu\n", spanX, spanZ,
                     strideUsed, refined.size());
    }
    if (opt.minCoverage > 0.0) {
        if (cancelRequested(cancel)) return none;
        // v3.5.11：最小覆盖率只做筛选，结果数量仍受「目标数量」约束
        // v3.15.5：过滤在 pickSpread 输出阶段完成（不再整表拷贝 filtered）。
        const double minCov = opt.minCoverage;
        const std::function<bool(const AfkCandidate&)> keep = [minCov](const AfkCandidate& cd) {
            return cd.coveragePercent / 100.0 >= minCov;
        };
        return pickSpread(refined, opt.topN, opt.minSeparation, cancel, &keep);
    }
    return pickSpread(refined, opt.topN, opt.minSeparation, cancel);
}

// v3.5.9：严格 1 格统计（面积 + 总权重都按格子精确计算）
// v3.5.13：修 x 轴区块坐标 —— 旧实现用「相对偏移」算 chunkX（z 轴却是绝对坐标），
//          导致统计按「把挂机点当成 x=0」的错位区块网格取样，数值与 plan()/内核精修不一致。
//          同时把圆/环边界改成整数判定（与 annulusSum、子偏移核完全同一口径：
//          包含 d² == R²、包含 d² == inner² 的格子）。
AfkPlanner::ExactMetrics AfkPlanner::measureExact(int blockX, int blockZ, const AfkPlanOptions& opt,
                                                  const SlimeChunkPredicate& isSlime)
{
    return measureRowsImpl(blockX, blockZ, opt, isSlime, -opt.radius, opt.radius, true, nullptr);
}

// v3.5.14：只统计一段行（供 GUI 把 8 个候选 × 若干行带并行铺满所有核心）
AfkPlanner::ExactMetrics AfkPlanner::measureExactRows(int blockX, int blockZ, const AfkPlanOptions& opt,
                                                      const SlimeChunkPredicate& isSlime, int dzFrom,
                                                      int dzTo, bool countChunks,
                                                      const std::atomic<bool>* cancel)
{
    ExactMetrics m = measureRowsImpl(blockX, blockZ, opt, isSlime, dzFrom, dzTo, countChunks, cancel);
    // 取消语义：一旦请求取消，不把「半截行带」的统计交给调用方（否则会被拼成假覆盖值）。
    if (cancelRequested(cancel)) return ExactMetrics{};
    return m;
}

// v3.5.14：候选列表的「严格 1 格」重算 —— 候选 × 行带 摊成任务并行，每线程自带一个 BiomeMap。
AfkPlanner::StrictStatsInfo AfkPlanner::measureStrictForCandidates(std::vector<AfkCandidate>& cands,
                                                                  const AfkPlanOptions& opt,
                                                                  const SlimeChunkPredicate& isSlime,
                                                                  int javaVersionId, int64_t seed, bool useBiome,
                                                                  const std::atomic<bool>* cancel)
{
    StrictStatsInfo info;
    const int nCands = static_cast<int>(cands.size());
    if (nCands <= 0) return info;
    // v3.19.x（strict-ring-gpu）：严格 GPU 模式下，严格 1 格统计改走 GPU ring_strict_stats
    //   （逐格 blocks / 逐格 1:4 群系权重 / 环带相交史莱姆区块数；权重网格由 chunkWeights 生成）。
    //   * 支持条件：unweighted，或所选版本为 Java 1.18+（GPU 群系权重 multi-noise）。
    //   * 严格模式失败 ⇒ strictGpuFail 写 gpuError，不写回 cands、不回退 CPU；
    //   * 旧版加权（Java 1.0–1.17.1）的 GPU 群系权重尚未实现（cubiomes layer 链），保留原 CPU
    //     路径并打印明确残差（不伪装成 GPU）。
    if (opt.gpuRequired) {
        if (opt.gpuScan == nullptr || !opt.gpuScan->available() || !opt.gpuScan->isGpuDevice()) {
            strictGpuFail(opt, "环形严格 1 格统计需要可用 GPU 会话（ringStrictStats）");
            return info;
        }
        const bool biomeGpu = !useBiome || gpuBiomeWeightSupportedForVersion(javaVersionId);
        if (biomeGpu) {
            std::vector<int32_t> flat(static_cast<size_t>(nCands) * 2);
            for (int i = 0; i < nCands; ++i) {
                flat[static_cast<size_t>(i) * 2] = cands[static_cast<size_t>(i)].x;
                flat[static_cast<size_t>(i) * 2 + 1] = cands[static_cast<size_t>(i)].z;
            }
            slime::RingStrictStatsRequest req;
            req.version = opt.version;
            req.worldSeed = opt.worldSeed;
            req.centers = flat.data();
            req.count = nCands;
            req.outerRadius = opt.radius;
            req.innerRadius = (std::max)(0, opt.innerRadius);
            req.useBiome = useBiome;
            req.javaVersionId = javaVersionId;
            req.worldGenType = static_cast<int>(opt.worldGen.type);
            req.singleBiomeId = opt.worldGen.singleBiomeId;
            req.weightPlatform = (opt.platform == Platform::Bedrock) ? 1 : 0;
            req.biomeSampleY = 39;
            req.statBands = (std::max)(1, (std::min)(16, opt.statBands));
            slime::RingStrictStatsResult res;
            std::string gerr;
            bool ok = false;
            {
                GpuBusyScope busy(opt);
                ok = opt.gpuScan->ringStrictStats(req, res, &gerr);
            }
            if (ok && (res.coveredBlocks.size() != static_cast<size_t>(nCands) ||
                       res.coveredWeight.size() != static_cast<size_t>(nCands) ||
                       res.coveredChunks.size() != static_cast<size_t>(nCands))) {
                ok = false;
                gerr = "GPU 严格统计输出数量不符（期望 " + std::to_string(nCands) + "，实际 blocks=" +
                       std::to_string(res.coveredBlocks.size()) + " weight=" +
                       std::to_string(res.coveredWeight.size()) + " chunks=" +
                       std::to_string(res.coveredChunks.size()) + "）";
            }
            if (!ok) {
                strictGpuFail(opt, "环形严格 1 格统计 GPU ring_strict_stats 失败：" +
                                       (gerr.empty() ? std::string("内核返回失败") : gerr));
                return info;
            }
            if (opt.gpuActivity) opt.gpuActivity->recordStatsOk();
            const double annulusArea =
                3.14159265358979323846 *
                (static_cast<double>(opt.radius) * opt.radius -
                 static_cast<double>(req.innerRadius) * req.innerRadius);
            for (int i = 0; i < nCands; ++i) {
                auto& cd = cands[static_cast<size_t>(i)];
                cd.coveredBlocks = res.coveredBlocks[static_cast<size_t>(i)];
                cd.coveredWeight = res.coveredWeight[static_cast<size_t>(i)];
                cd.coveredChunks = res.coveredChunks[static_cast<size_t>(i)];
                cd.coveragePercent =
                    annulusArea > 0.0 ? (static_cast<double>(cd.coveredBlocks) / annulusArea) * 100.0 : 0.0;
                cd.avgWeight = cd.coveredBlocks > 0 ? cd.coveredWeight / static_cast<double>(cd.coveredBlocks) : 0.0;
            }
            info.gpuUsed = true;
            std::fprintf(stderr, "[环形] GPU 严格统计（ring_strict_stats）：%d 个候选\n", nCands);
            return info;
        }
        std::fprintf(stderr,
                     "[环形] 严格 GPU：版本 %d 的群系权重尚无 GPU 实现（仅 Java 1.18+），严格 1 格统计仍为 CPU 残差\n",
                     javaVersionId);
    }
    const int bands = (std::max)(1, (std::min)(16, opt.statBands));
    const int rAll = opt.radius;
    const int rows = 2 * rAll + 1;
    std::vector<ExactMetrics> parts(static_cast<size_t>(nCands) * bands);
    std::vector<size_t> sampleCnt(parts.size(), 0), cellCnt(parts.size(), 0);
    const int poolThreads = plannerThreads();
#pragma omp parallel num_threads(poolThreads) if (nCands > 1)
    {
        std::unique_ptr<BiomeMap> localBiome;
        if (useBiome) {
            localBiome = std::make_unique<BiomeMap>();
        if (!localBiome->init(javaVersionId, seed, opt.worldGen)) localBiome.reset();
        }
#pragma omp for schedule(dynamic, 1)
        for (int t = 0; t < nCands * bands; ++t) {
            if (cancelRequested(cancel)) continue;
            const int ci = t / bands, b = t % bands;
            const auto& cd = cands[static_cast<size_t>(ci)];
            AfkPlanOptions weightedOpt = opt;
            BiomeWeightGrid wgrid;
            if (localBiome) {
                const int r = opt.radius + 8;
                const int bx0 = cd.x - r, bz0 = cd.z - r;
                const int c4x0 = bx0 >= 0 ? bx0 / 4 : -((-bx0 + 3) / 4);
                const int c4z0 = bz0 >= 0 ? bz0 / 4 : -((-bz0 + 3) / 4);
                const int gw2 = (2 * r) / 4 + 3, gh2 = gw2;
                if (gw2 > 0 && wgrid.init(localBiome.get(), opt.platform, 4, c4x0 * 4, c4z0 * 4, gw2, gh2,
                                          opt.biomeSampleY))
                    weightedOpt.weightAt = [&wgrid](int bx, int bz) { return wgrid.weightAt(bx, bz); };
            }
            const int r0 = -rAll + static_cast<int>(static_cast<long long>(rows) * b / bands);
            const int r1 = -rAll + static_cast<int>(static_cast<long long>(rows) * (b + 1) / bands) - 1;
            parts[static_cast<size_t>(t)] = measureExactRows(cd.x, cd.z, weightedOpt, isSlime, r0, r1, b == 0, cancel);
            sampleCnt[static_cast<size_t>(t)] = wgrid.samples();
            cellCnt[static_cast<size_t>(t)] = wgrid.cells();
        }
    }
    for (size_t t = 0; t < parts.size(); ++t) {
        info.samples += sampleCnt[t];
        info.cells += cellCnt[t];
    }
    // 取消路径绝不写回 cands：否则界面会拿到「部分行带 + 其它行带为 0」的假覆盖数据。
    if (cancelRequested(cancel)) return info;
    const double annulusArea =
        3.14159265358979323846 * (static_cast<double>(opt.radius) * opt.radius -
                                  static_cast<double>(opt.innerRadius) * opt.innerRadius);
    for (int ci = 0; ci < nCands; ++ci) {
        ExactMetrics em;
        for (int b = 0; b < bands; ++b) {
            const auto& p = parts[static_cast<size_t>(ci) * bands + b];
            em.coveredBlocks += p.coveredBlocks;
            em.coveredWeight += p.coveredWeight;
            em.coveredChunks += p.coveredChunks;   // 只有 b == 0 非零
        }
        em.coveragePercent =
            annulusArea > 0.0 ? (static_cast<double>(em.coveredBlocks) / annulusArea) * 100.0 : 0.0;
        auto& cd = cands[static_cast<size_t>(ci)];
        cd.coveredBlocks = em.coveredBlocks;
        cd.coveredWeight = em.coveredWeight;
        cd.coveredChunks = em.coveredChunks;
        cd.coveragePercent = em.coveragePercent;
        cd.avgWeight = em.coveredBlocks > 0 ? em.coveredWeight / static_cast<double>(em.coveredBlocks) : 0.0;
    }
    return info;
}

std::vector<std::pair<int, int>> AfkPlanner::k3UpperBoundSeeds(
    const AfkPlanOptions& opt, const std::vector<std::pair<int, int>>& seeds,
    const SlimeChunkPredicate& isSlime, int lowerBound, int errOverride)
{
    std::vector<std::pair<int, int>> out;
    if (seeds.empty() || !isSlime || opt.radius <= 0) return out;

    const int R = opt.radius;
    const int inner = (std::max)(0, opt.innerRadius);
    const int err = errOverride >= 0
                        ? errOverride
                        : static_cast<int>(std::ceil(4.0 * (R + inner) * std::sqrt(2.0)));
    const int d = (R + 15) / 16;
    const int side = 2 * d + 1;
    const int offsets[6] = { 0, 3, 6, 9, 12, 15 };

    std::vector<int> w(static_cast<size_t>(side) * side * 256, 0);
    for (int oy = 0; oy < 16; ++oy) {
        for (int ox = 0; ox < 16; ++ox) {
            for (int dy = -d; dy <= d; ++dy) {
                for (int dx = -d; dx <= d; ++dx) {
                    int n = 0;
                    for (int by = 0; by < 16; ++by) {
                        for (int bx = 0; bx < 16; ++bx) {
                            const int ry = dy * 16 + by - oy;
                            const int rx = dx * 16 + bx - ox;
                            const int d2 = rx * rx + ry * ry;
                            if (d2 >= inner * inner && d2 <= R * R) ++n;
                        }
                    }
                    w[(static_cast<size_t>(dy + d) * side + (dx + d)) * 256 +
                      static_cast<size_t>(oy * 16 + ox)] = n;
                }
            }
        }
    }

    // v3.19.0（strict-ring-weighted）：k3 上界复核的 36 个 offset 环带和也走 GPU sampleRingScores。
    //   每个 offset (ox,oy) 的核 = w[..][oy*16+ox]（与 CPU 同一张表）；36 次采样 × seeds。
    //   GPU 用 (version, worldSeed) 直接判定史莱姆区块；GUI 的 isSlime 即同参数 isSlimeChunk ⇒
    //   best 逐值一致，过滤集合与 CPU 完全相同。
    if (opt.gpuRequired) {
        if (!opt.gpuScan || !opt.gpuScan->available()) {
            strictGpuFail(opt, "k3 上界复核需要可用 GPU 会话（sampleRingScores）");
            return out;
        }
        const size_t n = seeds.size();
        std::vector<int32_t> flat(n * 2);
        for (size_t i = 0; i < n; ++i) {
            flat[2 * i] = seeds[i].first;
            flat[2 * i + 1] = seeds[i].second;
        }
        std::vector<int> best(n, 0);
        std::vector<int32_t> kernel(static_cast<size_t>(side) * side);
        std::vector<int32_t> scores;
        {
            GpuBusyScope busy(opt);
            for (int oy : offsets) {
                for (int ox : offsets) {
                    for (int dy = -d; dy <= d; ++dy)
                        for (int dx = -d; dx <= d; ++dx)
                            kernel[static_cast<size_t>(dy + d) * side + (dx + d)] =
                                w[(static_cast<size_t>(dy + d) * side + (dx + d)) * 256 +
                                  static_cast<size_t>(oy * 16 + ox)];
                    slime::SampleRingRequest req;
                    req.version = opt.version;
                    req.worldSeed = opt.worldSeed;
                    req.centers = flat.data();
                    req.count = static_cast<int>(n);
                    req.k = d;
                    req.kk = side;
                    req.kernel = kernel.data();
                    std::string gerr;
                    bool ok = opt.gpuScan->sampleRingScores(req, scores, &gerr);
                    if (ok && scores.size() != n) {
                        ok = false;
                        gerr = "GPU k3 采样输出数量不符（期望 " + std::to_string(n) + "，实际 " +
                               std::to_string(scores.size()) + "）";
                    }
                    if (!ok) {
                        if (opt.gpuActivity) opt.gpuActivity->failures.fetch_add(1, std::memory_order_relaxed);
                        strictGpuFail(opt, "k3 上界复核 GPU sampleRingScores 失败：" +
                                               (gerr.empty() ? std::string("内核返回失败") : gerr));
                        return out;
                    }
                    if (opt.gpuActivity) opt.gpuActivity->recordSampleOk();
                    for (size_t i = 0; i < n; ++i)
                        best[i] = (std::max)(best[i], static_cast<int>(scores[i]));
                }
            }
        }
        out.reserve(n);
        for (size_t i = 0; i < n; ++i)
            if (best[i] + err >= lowerBound) out.push_back(seeds[i]);
        return out;
    }

    out.reserve(seeds.size());
    for (const auto& s : seeds) {
        int best = 0;
        for (int oy : offsets) {
            for (int ox : offsets) {
                int c = 0;
                for (int dy = -d; dy <= d; ++dy) {
                    for (int dx = -d; dx <= d; ++dx) {
                        if (!isSlime(s.first + dx, s.second + dy)) continue;
                        c += w[(static_cast<size_t>(dy + d) * side + (dx + d)) * 256 +
                               static_cast<size_t>(oy * 16 + ox)];
                    }
                }
                best = (std::max)(best, c);
            }
        }
        if (best + err >= lowerBound) out.push_back(s);
    }
    return out;
}

std::vector<AfkCandidate> AfkPlanner::planBruteForce(const AfkPlanOptions& opt, const SlimeChunkPredicate& isSlime)
{
    std::vector<AfkCandidate> all;
    if (!isSlime || !opt.area.valid() || opt.radius <= 0) return all;
    int bx0, bz0, bx1, bz1;
    chunkRectToBlocks(opt.area, bx0, bz0, bx1, bz1);
    for (int z = bz0; z <= bz1; ++z) {
        for (int x = bx0; x <= bx1; ++x) {
            const AfkCandidate c = evaluate(x, z, opt.radius, isSlime);
            if (c.coveredBlocks > 0) all.push_back(c);
        }
    }
    return pickSpread(all, opt.topN, opt.minSeparation);
}

} // namespace slime
