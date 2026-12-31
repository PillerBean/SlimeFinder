// GpuSession.cpp - GPU 加速会话实现
#include "gpu/GpuSession.h"
#include "core/JavaRare.h"            // 相位复用打包字路径的 rare-rejection 修正
#include "core/MultiFarmGpuLimits.h" // v3.15.3：多人农场 GPU 窗口得分候选上限（显存自适应）
#include "utils/SehGuard.h"
#include "gpu/ClApi.h"
#include "slime_kernel_embed.h" // 生成的 kSlimeKernelSource（源自 slime_kernel.cl）
#include "biome_kernel_embed.h" // v3.19.x: kBiomeKernelSource（源自 biome_kernel.cl）

#include "core/BiomeMap.h"     // v3.19.x: selfCheck CPU reference for biome weights
#include "core/GpuBiomeWeight.h"
#include "core/SpawnWeights.h"
#include "gpu/GpuBiome.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <limits>
#include <mutex>
#include <string>
#include <utility>
#include <vector>
#include <queue>
#include <algorithm>

#ifndef CL_DEVICE_BOARD_NAME_AMD
// AMD board-name extension (not part of the OpenCL 1.2 core headers).
#define CL_DEVICE_BOARD_NAME_AMD 0x4038
#endif

namespace slimegpu {
// 由 init() 按设备 vendor 字符串设置（AMD only）。
bool g_h1PhaseVendorIsAmd = false;
thread_local int g_h1PhaseThreadOverride = 0;

namespace {

// 调试开关：环境变量 SLIME_GPU_DEBUG=1（输出走 stderr，避免 stdout 缓冲丢失）
bool dbgEnv()
{
    const char* e = std::getenv("SLIME_GPU_DEBUG");
    return e && *e == '1';
}

// v3.19.0：诊断/测试开关 SLIME_GPU_DISABLE_KERNELS=a,b,c（默认未设置）。
// 命中名字的内核在 buildProgram 中不创建；用于验证 selfCheck 的「必需内核缺失」失败路径。
bool envDisablesKernel(const char* name)
{
    const char* e = std::getenv("SLIME_GPU_DISABLE_KERNELS");
    if (!e || !*e || !name || !*name) return false;
    const size_t nameLen = std::strlen(name);
    const char* p = e;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ',') ++p;
        const char* s = p;
        while (*p && *p != ',') ++p;
        const char* t = p;
        while (t > s && (t[-1] == ' ' || t[-1] == '\t')) --t;
        if (static_cast<size_t>(t - s) == nameLen && std::memcmp(s, name, nameLen) == 0) return true;
    }
    return false;
}

// v3.14.0-H1（研究变体）：认证式两级预筛。锚点 tile 步长 = 4 锚点/块 × 60 块 = 240，
//   必须与 slime_kernel.cl 的 DENS_H1_STRIDE / DENS_H1_BLOCKS 保持一致。
constexpr int kH1AnchorStride = 240;

// v3.14.0 H1 生产接入：默认启用 H1；SLIME_RING_H1=0 可回退基线（A/B/故障兜底）。
// H1 只实现 g=15（生产规格），且只作用于非 early-stop 的通用密度路径。
bool ringH1Requested()
{
    static const bool v = [] {
        const char* e = std::getenv("SLIME_RING_H1");
        return !(e != nullptr && e[0] == '0');
    }();
    return v;
}

// 每进程只打印一次 H1 选择结果（stderr），便于基准日志留痕/核对是否真的走了 H1。
void logH1Once(bool active, const char* reason)
{
    static std::atomic<bool> logged{false};
    if (logged.exchange(true)) return;
    if (active) {
        std::fprintf(stderr,
                     "[gpu] H1 认证式两级预筛已启用：kernel=density_stream_h1 g=15 tile=256 stride=%d\n",
                     kH1AnchorStride);
    } else {
        std::fprintf(stderr, "[gpu] SLIME_RING_H1 未生效（%s），使用基线 density_stream\n",
                     reason ? reason : "unknown");
    }
}

std::string queryPlatformString(const ClApi& api, cl_platform_id p, cl_platform_info param)
{
    size_t sz = 0;
    if (api.pfnGetPlatformInfo(p, param, 0, nullptr, &sz) != CL_SUCCESS || sz == 0) return {};
    std::string s(sz, '\0');
    if (api.pfnGetPlatformInfo(p, param, sz, &s[0], nullptr) != CL_SUCCESS) return {};
    while (!s.empty() && s.back() == '\0') s.pop_back();
    return s;
}

std::string queryDeviceString(const ClApi& api, cl_device_id d, cl_device_info param)
{
    size_t sz = 0;
    if (api.pfnGetDeviceInfo(d, param, 0, nullptr, &sz) != CL_SUCCESS || sz == 0) return {};
    std::string s(sz, '\0');
    if (api.pfnGetDeviceInfo(d, param, sz, &s[0], nullptr) != CL_SUCCESS) return {};
    while (!s.empty() && s.back() == '\0') s.pop_back();
    return s;
}

template <typename T>
bool queryDevice(const ClApi& api, cl_device_id d, cl_device_info param, T& out)
{
    return api.pfnGetDeviceInfo(d, param, sizeof(T), &out, nullptr) == CL_SUCCESS;
}

// 设备可用性检查 + 信息填充；返回是否可用（CL_DEVICE_AVAILABLE == CL_TRUE）
bool fillDeviceInfo(const ClApi& api, cl_platform_id plat, cl_device_type type,
                    cl_device_id dev, GpuDeviceInfo& info)
{
    cl_bool avail = CL_FALSE;
    if (!queryDevice(api, dev, CL_DEVICE_AVAILABLE, avail)) return false;
    if (avail != CL_TRUE) return false;

    // v3.19.0（strict-backend）：不信任「按 GPU 类型枚举出来的就是 GPU」，直接查询设备
    // 自身 CL_DEVICE_TYPE：只有真实 GPU 才标记 isGpu；CPU/加速器/自定义设备一律不认。
    cl_device_type actualType = 0;
    if (!queryDevice(api, dev, CL_DEVICE_TYPE, actualType)) actualType = type;
    info.isGpu = (actualType & CL_DEVICE_TYPE_GPU) != 0;
    info.platformName = queryPlatformString(api, plat, CL_PLATFORM_NAME);
    info.platformVendor = queryPlatformString(api, plat, CL_PLATFORM_VENDOR);
    info.platformVersion = queryPlatformString(api, plat, CL_PLATFORM_VERSION);
    info.name = queryDeviceString(api, dev, CL_DEVICE_NAME);
    // AMD 的 CL_DEVICE_NAME 在部分驱动上只有架构代号（如 gfx1031），
    // 同一架构可能对应多张显卡；优先用板卡名扩展，拿到用户实际显卡型号。
    // 非 AMD / 不支持该扩展时返回空，自然保留 CL_DEVICE_NAME。
    {
        const std::string board =
            queryDeviceString(api, dev, static_cast<cl_device_info>(CL_DEVICE_BOARD_NAME_AMD));
        if (!board.empty()) info.name = board;
    }
    info.vendor = queryDeviceString(api, dev, CL_DEVICE_VENDOR);
    info.driverVersion = queryDeviceString(api, dev, CL_DRIVER_VERSION);
    info.deviceVersion = queryDeviceString(api, dev, CL_DEVICE_VERSION);
    info.extensions = queryDeviceString(api, dev, CL_DEVICE_EXTENSIONS);
    queryDevice(api, dev, CL_DEVICE_MAX_COMPUTE_UNITS, info.maxComputeUnits);
    queryDevice(api, dev, CL_DEVICE_MAX_CLOCK_FREQUENCY, info.maxClockMhz);
    queryDevice(api, dev, CL_DEVICE_GLOBAL_MEM_SIZE, info.globalMemBytes);
    queryDevice(api, dev, CL_DEVICE_LOCAL_MEM_SIZE, info.localMemBytes);
    queryDevice(api, dev, CL_DEVICE_MAX_WORK_GROUP_SIZE, info.maxWorkGroupSize);
    queryDevice(api, dev, CL_DEVICE_ADDRESS_BITS, info.addressBits);
    queryDevice(api, dev, CL_DEVICE_MAX_MEM_ALLOC_SIZE, info.maxMemAllocBytes);
    // 各维度工作组上限（size_t[3]）：2D kernel 的局部尺寸必须逐维满足
    {
        size_t dims[3] = { 0, 0, 0 };
        if (api.pfnGetDeviceInfo(dev, CL_DEVICE_MAX_WORK_ITEM_SIZES, sizeof(dims), dims, nullptr) == CL_SUCCESS) {
            info.maxWorkItemSizes[0] = dims[0];
            info.maxWorkItemSizes[1] = dims[1];
            info.maxWorkItemSizes[2] = dims[2];
        }
    }
    return true;
}

// 仅用于「被拒绝设备」的中文说明（init 失败信息可见，便于用户诊断）。
std::string deviceTypeLabel(cl_device_type t)
{
    if ((t & CL_DEVICE_TYPE_CPU) != 0) return "OpenCL CPU 设备";
    if ((t & CL_DEVICE_TYPE_ACCELERATOR) != 0) return "OpenCL 加速器设备";
    if ((t & CL_DEVICE_TYPE_CUSTOM) != 0) return "OpenCL 自定义设备";
    if ((t & CL_DEVICE_TYPE_GPU) != 0) return "OpenCL GPU 设备";
    return "非 GPU 设备";
}

cl_device_type queryDeviceType(const ClApi& api, cl_device_id d, cl_device_type fallback)
{
    cl_device_type t = 0;
    if (!queryDevice(api, d, CL_DEVICE_TYPE, t)) return fallback;
    return t;
}

// 选择得分：GPU 远高于 CPU；同类内比较计算单元数 x 时钟
uint64_t deviceScore(const GpuDeviceInfo& info)
{
    uint64_t base = info.isGpu ? (1ULL << 52) : (1ULL << 30);
    return base + info.maxComputeUnits * 65536ULL + info.maxClockMhz;
}

std::string buildLog(const ClApi& api, cl_program prog, cl_device_id dev)
{
    cl_build_status st = CL_BUILD_NONE;
    if (api.pfnGetProgramBuildInfo(prog, dev, CL_PROGRAM_BUILD_STATUS, sizeof(st), &st, nullptr) != CL_SUCCESS) {
        return {};
    }
    size_t sz = 0;
    if (api.pfnGetProgramBuildInfo(prog, dev, CL_PROGRAM_BUILD_LOG, 0, nullptr, &sz) != CL_SUCCESS || sz == 0) {
        return {};
    }
    std::string s(sz, '\0');
    api.pfnGetProgramBuildInfo(prog, dev, CL_PROGRAM_BUILD_LOG, sz, &s[0], nullptr);
    return s;
}

} // namespace

// 持有全部 OpenCL 对象（不透明，避免向公共头泄漏 CL 类型）
struct GpuSession::Impl {
    std::mutex mu; // v3.2.0：引擎分块路径多线程并发调用扫描 → 串行化（GPU 单队列语义）
    ClApi api;
    cl_context ctx = nullptr;
    cl_command_queue queue = nullptr;
    cl_program program = nullptr;
    cl_kernel kJava = nullptr;
    cl_kernel kJavaWords = nullptr;   // v3.7.3
    // v3.16.x 原型：相位复用打包字内核（默认关闭；SLIME_GPU_PHASE_WORDS=1 启用）
    cl_kernel kJavaWordsPhase4 = nullptr;
    cl_kernel kJavaWordsPhase8 = nullptr;
    cl_kernel kJavaWordsPhase15 = nullptr;
    // v3.7.7：环形覆盖的前缀表常驻显存（同一会话内反复搜索时不再每次重新分配/上传）
    cl_mem prefBuf = nullptr;
    size_t prefCap = 0;
    cl_kernel kBedrockWords = nullptr; // v3.7.4
    cl_kernel kAnnulus = nullptr;      // v3.7.6
    cl_kernel kDensityStream = nullptr; // v3.8.1
    cl_kernel kDensityStreamH1 = nullptr; // v3.14.0-H1（SLIME_RING_H1=1；可选增强）
    // v3.16.x 原型：H1 相位复用 fill/stage（默认关闭；SLIME_RING_H1_PHASE=1 启用）
    cl_kernel kH1PhaseFill1 = nullptr;
    cl_kernel kH1PhaseFill15 = nullptr;
    cl_kernel kH1PhaseStage1 = nullptr;
    cl_kernel kH1PhaseStage15 = nullptr;
    cl_kernel kH1PhaseStage15Fast = nullptr;
    cl_kernel kH1PhaseStage15C = nullptr;
    cl_kernel kH1PhaseFill15C = nullptr;
    cl_kernel kH1PackCompact = nullptr;
    cl_kernel kPatternStream = nullptr; // v3.8.4
    cl_kernel kSampleRing = nullptr;    // v3.16.x
    cl_kernel kSampleRingWeighted = nullptr; // v3.19.0 strict-ring-weighted
    cl_kernel kWindowScores = nullptr;  // v3.15.1 多人农场窗口加权得分
    cl_kernel kMultiFarmTopK = nullptr; // v3.18.5 多人农场穷举候选池 top-K
    cl_kernel kFastEval = nullptr;      // v3.19.x strict-fast-eval 快速档逐位置 GPU 评估
    // v3.19.y（strict-mf-local）：多人农场 GPU 局域交换 + 精确并集评分
    cl_kernel kMultiFarmMicroPrefixRows = nullptr;
    cl_kernel kMultiFarmMicroPrefixCols = nullptr;
    cl_kernel kMultiFarmLocalSearch = nullptr;
    cl_kernel kBedrock = nullptr;
    cl_mem outBuf = nullptr;
    size_t outCap = 0;

    // v3.19.x（strict-biome）：Java 1.18+ 群系权重（独立 OpenCL program，需 cl_khr_fp64）。
    cl_program biomeProgram = nullptr;
    cl_kernel kBiomeWeights = nullptr;
    std::string biomeBuildError; // 若构建失败：原因（用于 selfCheck / chunkWeights 报错）
    // 最近一次 chunkWeights 的 per-seed 表缓存（同一 seed/version/worldgen/platform 复用）。
    bool biomeCacheValid = false;
    int biomeJavaVersionId = -1;
    int64_t biomeSeed = 0;
    int biomeWorldGenType = -1;
    int biomeSingleBiomeId = -1;
    int biomeWeightPlatform = -1;
    int biomeBtLen = 0;
    int biomeBtOrder = 0;
    int biomeBtPlus1 = 0;
    int biomeSplRoot = -1;
    int biomeSingleIdArg = -1;
    uint64_t biomeVoronoiSha = 0;
    // 0 octData, 1 perm, 2 permH2, 3 octStart, 4 octCount, 5 noiseAmp,
    // 6 splLoc, 7 splDer, 8 splMeta, 9 btSteps, 10 btParam, 11 btNodes, 12 weightLut
    cl_mem biomeBuf[13] = {};
    cl_mem biomeOutBuf = nullptr;
    size_t biomeOutCap = 0;

    cl_platform_id platform = nullptr;
    cl_device_id device = nullptr;
};

GpuSession::~GpuSession()
{
    if (!m_impl) return;
    if (m_impl->kJava) m_impl->api.pfnReleaseKernel(m_impl->kJava);
    if (m_impl->kJavaWords) m_impl->api.pfnReleaseKernel(m_impl->kJavaWords);
    if (m_impl->kJavaWordsPhase4) m_impl->api.pfnReleaseKernel(m_impl->kJavaWordsPhase4);
    if (m_impl->kJavaWordsPhase8) m_impl->api.pfnReleaseKernel(m_impl->kJavaWordsPhase8);
    if (m_impl->kJavaWordsPhase15) m_impl->api.pfnReleaseKernel(m_impl->kJavaWordsPhase15);
    if (m_impl->kBedrockWords) m_impl->api.pfnReleaseKernel(m_impl->kBedrockWords);
    if (m_impl->kAnnulus) m_impl->api.pfnReleaseKernel(m_impl->kAnnulus);
    if (m_impl->kDensityStream) m_impl->api.pfnReleaseKernel(m_impl->kDensityStream);
    if (m_impl->kDensityStreamH1) m_impl->api.pfnReleaseKernel(m_impl->kDensityStreamH1);
    if (m_impl->kH1PhaseFill1) m_impl->api.pfnReleaseKernel(m_impl->kH1PhaseFill1);
    if (m_impl->kH1PhaseFill15) m_impl->api.pfnReleaseKernel(m_impl->kH1PhaseFill15);
    if (m_impl->kH1PhaseStage1) m_impl->api.pfnReleaseKernel(m_impl->kH1PhaseStage1);
    if (m_impl->kH1PhaseStage15) m_impl->api.pfnReleaseKernel(m_impl->kH1PhaseStage15);
    if (m_impl->kH1PhaseStage15Fast) m_impl->api.pfnReleaseKernel(m_impl->kH1PhaseStage15Fast);
    if (m_impl->kH1PhaseStage15C) m_impl->api.pfnReleaseKernel(m_impl->kH1PhaseStage15C);
    if (m_impl->kH1PhaseFill15C) m_impl->api.pfnReleaseKernel(m_impl->kH1PhaseFill15C);
    if (m_impl->kH1PackCompact) m_impl->api.pfnReleaseKernel(m_impl->kH1PackCompact);
    if (m_impl->kPatternStream) m_impl->api.pfnReleaseKernel(m_impl->kPatternStream);
    if (m_impl->kSampleRing) m_impl->api.pfnReleaseKernel(m_impl->kSampleRing);
    if (m_impl->kSampleRingWeighted) m_impl->api.pfnReleaseKernel(m_impl->kSampleRingWeighted);
    if (m_impl->kWindowScores) m_impl->api.pfnReleaseKernel(m_impl->kWindowScores);
    if (m_impl->kMultiFarmTopK) m_impl->api.pfnReleaseKernel(m_impl->kMultiFarmTopK);
    if (m_impl->kFastEval) m_impl->api.pfnReleaseKernel(m_impl->kFastEval);
    if (m_impl->kMultiFarmMicroPrefixRows) m_impl->api.pfnReleaseKernel(m_impl->kMultiFarmMicroPrefixRows);
    if (m_impl->kMultiFarmMicroPrefixCols) m_impl->api.pfnReleaseKernel(m_impl->kMultiFarmMicroPrefixCols);
    if (m_impl->kMultiFarmLocalSearch) m_impl->api.pfnReleaseKernel(m_impl->kMultiFarmLocalSearch);
    if (m_impl->prefBuf) m_impl->api.pfnReleaseMemObject(m_impl->prefBuf);
    if (m_impl->kBedrock) m_impl->api.pfnReleaseKernel(m_impl->kBedrock);
    // v3.19.x（strict-biome）：群系权重 program / kernel / 缓存缓冲。
    for (cl_mem m : m_impl->biomeBuf)
        if (m) m_impl->api.pfnReleaseMemObject(m);
    if (m_impl->biomeOutBuf) m_impl->api.pfnReleaseMemObject(m_impl->biomeOutBuf);
    if (m_impl->kBiomeWeights) m_impl->api.pfnReleaseKernel(m_impl->kBiomeWeights);
    if (m_impl->biomeProgram) m_impl->api.pfnReleaseProgram(m_impl->biomeProgram);
    if (m_impl->program) m_impl->api.pfnReleaseProgram(m_impl->program);
    if (m_impl->outBuf) m_impl->api.pfnReleaseMemObject(m_impl->outBuf);
    if (m_impl->queue) m_impl->api.pfnReleaseCommandQueue(m_impl->queue);
    if (m_impl->ctx) m_impl->api.pfnReleaseContext(m_impl->ctx);
    m_impl->api.closeModule();
    delete m_impl;
    m_impl = nullptr;
}

bool GpuSession::init(std::string* err)
{
    // v3.2.1：异常兜底——OpenCL 驱动/库在异常机器上的任何 C++ 异常都转为失败返回，
    // 保证 GUI/引擎侧「不可用即回退 CPU」，绝不外抛导致崩溃。
    try {
        return initImpl(err);
    } catch (const std::exception& e) {
        m_lastError = std::string("GPU 初始化异常：") + e.what();
    } catch (...) {
        m_lastError = "GPU 初始化异常：未知错误";
    }
    if (err) *err = m_lastError;
    return false;
}

bool GpuSession::initImpl(std::string* err)
{
    if (err) err->clear();
    m_selfCheckPassed.store(false, std::memory_order_relaxed); // 重新初始化即作废旧自检结果
    const bool dbg = dbgEnv();
    // 测试开关（仅诊断，默认不设置）：把真实 GPU 的 CL_DEVICE_TYPE 伪装成 CPU，用于在
    // 没有 OpenCL CPU 运行时的机器上验证「不信任枚举类型、按设备自身类型拒绝」分支。
    // 它只会让 init 更严格（拒绝），不会放宽任何接受条件。
    const char* spoofEnv = std::getenv("SLIME_GPU_TEST_SPOOF_CPU_TYPE");
    const bool spoofCpuType = spoofEnv && spoofEnv[0] == '1' && spoofEnv[1] == '\0';

    std::vector<std::string> modules;
    collectCandidateModules(modules);
    if (dbg) {
        std::fprintf(stderr, "[gpu-dbg] candidates: %zu\n", modules.size());
        for (const auto& m : modules) std::fprintf(stderr, "    %s\n", m.c_str());
    }

    // 依次尝试每个模块，记录（模块、平台、设备、得分）最优项
    ClApi bestApi;
    cl_platform_id bestPlatform = nullptr;
    cl_device_id bestDevice = nullptr;
    GpuDeviceInfo bestInfo;
    std::string bestModule;
    uint64_t bestScore = 0;
    // v3.19.0：被拒绝的非 GPU 设备（用于给出明确中文错误；绝不作为回退候选）。
    std::vector<std::string> rejectedNonGpu;

    for (const std::string& mod : modules) {
        ClApi trial;
        if (!trial.openModule(mod)) {
            if (dbg) std::fprintf(stderr, "[gpu-dbg] openModule FAILED: %s (err=%lu)\n", mod.c_str(),
                                  (unsigned long)GetLastError());
            continue;
        }
        if (dbg) std::fprintf(stderr, "[gpu-dbg] openModule OK: %s\n", mod.c_str());

        cl_uint np = 0;
        // v3.6.2：驱动在 clGetPlatformIDs 里崩（0xC0000005）时按"不可用"处理，不让进程消失
        cl_int prc = CL_SUCCESS;
        bool sehOk = slime::seh::guard([&] { prc = trial.pfnGetPlatformIDs(0, nullptr, &np); });
        if (!sehOk) {
            std::fprintf(stderr, "[gpu] 驱动异常（clGetPlatformIDs / SEH），跳过该模块\n");
            continue;
        }
        if (prc != CL_SUCCESS || np == 0) {
            if (dbg) std::fprintf(stderr, "[gpu-dbg]   platforms=0 (rc=%d)\n", (int)prc);
            trial.closeModule();
            continue;
        }
        std::vector<cl_platform_id> plats(np);
        if (trial.pfnGetPlatformIDs(np, plats.data(), &np) != CL_SUCCESS || np == 0) {
            trial.closeModule();
            continue;
        }
        if (dbg) std::fprintf(stderr, "[gpu-dbg]   platforms=%u\n", np);

        // 模块内先选最优（同一模块只需提交一次函数表）
        cl_platform_id localPlat = nullptr;
        cl_device_id localDev = nullptr;
        GpuDeviceInfo localInfo;
        uint64_t localScore = 0;

        // v3.19.0（strict-backend）：只枚举 GPU 设备，彻底移除 CPU 回退。
        // 诊断/测试开关 SLIME_GPU_FORCE_CPU_DEVICE=1：强制只枚举 CPU 设备，用于端到端
        // 验证「OpenCL CPU 设备必须被拒绝」路径（此时 init 必然失败，并列出被拒绝设备）。
        const char* forceCpuEnv = std::getenv("SLIME_GPU_FORCE_CPU_DEVICE");
        const bool forceCpu = forceCpuEnv && forceCpuEnv[0] == '1' && forceCpuEnv[1] == '\0';
        const cl_device_type kinds[1] = {
            static_cast<cl_device_type>(forceCpu ? CL_DEVICE_TYPE_CPU : CL_DEVICE_TYPE_GPU)};
        int platIdx = 0;
        for (cl_platform_id plat : plats) {
            if (dbg) {
                std::string pn = queryPlatformString(trial, plat, CL_PLATFORM_NAME);
                std::fprintf(stderr, "[gpu-dbg]     platform[%d] %s\n", platIdx, pn.c_str());
            }
            ++platIdx;
            for (cl_device_type kind : kinds) {
                cl_uint nd = 0;
                cl_int drc = trial.pfnGetDeviceIDs(plat, kind, 0, nullptr, &nd);
                if (drc != CL_SUCCESS || nd == 0) {
                    if (dbg) std::fprintf(stderr, "[gpu-dbg]       devs %s=0 (rc=%d)\n",
                                          forceCpu ? "CPU" : "GPU", (int)drc);
                    continue;
                }
                std::vector<cl_device_id> devs(nd);
                if (trial.pfnGetDeviceIDs(plat, kind, nd, devs.data(), &nd) != CL_SUCCESS) continue;
                if (dbg) std::fprintf(stderr, "[gpu-dbg]       devs %s=%u\n",
                                      forceCpu ? "CPU" : "GPU", nd);
                for (cl_device_id dev : devs) {
                    if (dbg) {
                        std::string dn = queryDeviceString(trial, dev, CL_DEVICE_NAME);
                        cl_bool av = CL_FALSE;
                        trial.pfnGetDeviceInfo(dev, CL_DEVICE_AVAILABLE, sizeof(av), &av, nullptr);
                        std::fprintf(stderr, "[gpu-dbg]         dev \"%s\" available=%d\n", dn.c_str(), (int)av);
                    }
                    // v3.19.0：设备自身 CL_DEVICE_TYPE 必须是 GPU；CPU/加速器/自定义设备
                    // 即使被驱动列在 GPU 查询结果中也拒绝（不信任枚举类型）。
                    const cl_device_type queriedType = queryDeviceType(trial, dev, kind);
                    const cl_device_type actualType =
                        (spoofCpuType && (queriedType & CL_DEVICE_TYPE_GPU) != 0)
                            ? static_cast<cl_device_type>(CL_DEVICE_TYPE_CPU)
                            : queriedType;
                    if ((actualType & CL_DEVICE_TYPE_GPU) == 0) {
                        const std::string dn = queryDeviceString(trial, dev, CL_DEVICE_NAME);
                        rejectedNonGpu.push_back((dn.empty() ? std::string("?") : dn) + "（" +
                                                 deviceTypeLabel(actualType) + "）");
                        if (dbg) std::fprintf(stderr, "[gpu-dbg]         REJECT non-GPU (%s)\n",
                                              deviceTypeLabel(actualType).c_str());
                        continue;
                    }
                    GpuDeviceInfo info;
                    if (!fillDeviceInfo(trial, plat, kind, dev, info)) continue;
                    if (!info.isGpu) { // 双保险（fillDeviceInfo 已按 CL_DEVICE_TYPE 设置）
                        const std::string dn = queryDeviceString(trial, dev, CL_DEVICE_NAME);
                        rejectedNonGpu.push_back((dn.empty() ? std::string("?") : dn) + "（非 GPU）");
                        continue;
                    }
                    uint64_t score = deviceScore(info);
                    if (score > localScore) {
                        localScore = score;
                        localInfo = std::move(info);
                        localPlat = plat;
                        localDev = dev;
                    }
                }
            }
        }

        if (localDev && localScore > bestScore) {
            bestApi.closeModule(); // 释放先前接管（若有）的模块
            bestScore = localScore;
            bestInfo = std::move(localInfo);
            bestPlatform = localPlat;
            bestDevice = localDev;
            bestModule = mod;
            bestApi = std::move(trial);
        }
        trial.closeModule(); // 已接管时 module 为空，安全无操作

        // 已获得可用 GPU 即停止：同一驱动被多次加载（loader 派发 + 直连）会破坏运行时状态
        if (bestDevice && bestInfo.isGpu) {
            if (dbg) std::fprintf(stderr, "[gpu-dbg] adopt GPU done, stop scanning\n");
            break;
        }
    }

    if (!bestDevice) {
        if (!rejectedNonGpu.empty()) {
            std::string names;
            const size_t show = (std::min)(rejectedNonGpu.size(), size_t{ 4 });
            for (size_t i = 0; i < show; ++i) {
                if (!names.empty()) names += "、";
                names += rejectedNonGpu[i];
            }
            if (rejectedNonGpu.size() > show) {
                names += " 等 " + std::to_string(rejectedNonGpu.size()) + " 个";
            }
            m_lastError = "未找到可用的真实 GPU 设备：已明确拒绝 " +
                          std::to_string(rejectedNonGpu.size()) + " 个非 GPU 设备（" + names +
                          "）。GPU 模式必须使用 CL_DEVICE_TYPE_GPU，不回退 CPU。";
        } else {
            m_lastError = "未找到可用的 OpenCL GPU 设备（已尝试 " + std::to_string(modules.size()) +
                          " 个模块；GPU 模式必须使用真实物理 GPU，不回退 CPU）。";
        }
        if (err) *err = m_lastError;
        return false;
    }
    if (!bestInfo.isGpu) { // 理论不可达：拒绝任何非 GPU 设备作为回退
        m_lastError = "拒绝非 GPU 设备（CL_DEVICE_TYPE_GPU 校验失败），GPU 模式不回退 CPU";
        if (err) *err = m_lastError;
        return false;
    }
    if (dbg) std::fprintf(stderr, "[gpu-dbg] adopt module=%s device=%s\n",
                          bestModule.c_str(), bestInfo.name.c_str());

    m_impl = new Impl();
    m_impl->api = std::move(bestApi);
    m_impl->platform = bestPlatform;
    m_impl->device = bestDevice;
    m_device = std::move(bestInfo);
    m_modulePath = std::move(bestModule);

    // context（绑定平台）+ 命令队列
    cl_context_properties props[3] = {CL_CONTEXT_PLATFORM,
                                      reinterpret_cast<cl_context_properties>(bestPlatform), 0};
    cl_int rc = CL_SUCCESS;
    if (dbg) {
        auto& api = m_impl->api;
        HMODULE hmod = (HMODULE)api.module;
        const unsigned char* ep = (const unsigned char*)api.pfnCreateContext;
        std::fprintf(stderr, "[gpu-dbg] clCreateContext... pfn=%p module=%p firstbytes=%02X %02X %02X %02X %02X %02X %02X %02X\n",
                     (void*)api.pfnCreateContext, (void*)hmod,
                     ep[0], ep[1], ep[2], ep[3], ep[4], ep[5], ep[6], ep[7]);
    }
    // v3.6.2：同上 —— 某些驱动在 clCreateContext 里直接崩
    const bool ctxSeh = slime::seh::guard([&] {
        m_impl->ctx = m_impl->api.pfnCreateContext(props, 1, &m_impl->device, nullptr, nullptr, &rc);
    });
    if (!ctxSeh) {
        std::fprintf(stderr, "[gpu] 驱动异常（clCreateContext / SEH），GPU 不可用\n");
        m_impl->ctx = nullptr;
        return false;
    }
    if (dbg) std::fprintf(stderr, "[gpu-dbg] clCreateContext rc=%d ctx=%p\n", (int)rc, (void*)m_impl->ctx);
    if (!m_impl->ctx || rc != CL_SUCCESS) {
        m_lastError = std::string("clCreateContext 失败: ") + clErrorText(rc);
        if (err) *err = m_lastError;
        delete m_impl;
        m_impl = nullptr;
        return false;
    }
    if (dbg) std::fprintf(stderr, "[gpu-dbg] clCreateCommandQueue...\n");
    m_impl->queue = m_impl->api.pfnCreateCommandQueue(m_impl->ctx, m_impl->device, 0, &rc);
    if (dbg) std::fprintf(stderr, "[gpu-dbg] clCreateCommandQueue rc=%d queue=%p\n", (int)rc, (void*)m_impl->queue);
    if (!m_impl->queue || rc != CL_SUCCESS) {
        m_lastError = std::string("clCreateCommandQueue 失败: ") + clErrorText(rc);
        if (err) *err = m_lastError;
        delete m_impl;
        m_impl = nullptr;
        return false;
    }
    if (dbg) std::fprintf(stderr, "[gpu-dbg] buildProgram...\n");

    if (!buildProgram(err)) {
        delete m_impl;
        m_impl = nullptr;
        return false;
    }

    {
        std::string v = m_device.vendor + " " + m_device.platformVendor + " " + m_device.name;
        for (char& c : v) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        g_h1PhaseVendorIsAmd = v.find("amd") != std::string::npos ||
                              v.find("advanced micro devices") != std::string::npos;
    }
    m_ready = true;
    return true;
}

bool GpuSession::buildProgram(std::string* err)
{
    cl_int rc = CL_SUCCESS;
    const char* src = kSlimeKernelSource;
    size_t srcLen = std::strlen(src);
    m_impl->program = m_impl->api.pfnCreateProgramWithSource(m_impl->ctx, 1, &src, &srcLen, &rc);
    if (!m_impl->program || rc != CL_SUCCESS) {
        m_lastError = std::string("clCreateProgramWithSource 失败: ") + clErrorText(rc);
        if (err) *err = m_lastError;
        return false;
    }
    rc = m_impl->api.pfnBuildProgram(m_impl->program, 1, &m_impl->device, nullptr, nullptr, nullptr);
    m_kernelBuildLog = buildLog(m_impl->api, m_impl->program, m_impl->device);
    if (dbgEnv()) std::fprintf(stderr, "[gpu-dbg] clBuildProgram rc=%d loglen=%zu\n", (int)rc,
                               m_kernelBuildLog.size());
    if (rc != CL_SUCCESS) {
        m_lastError = std::string("内核编译失败: ") + clErrorText(rc);
        if (!m_kernelBuildLog.empty()) {
            m_lastError += "\n--- 构建日志 ---\n" + m_kernelBuildLog;
        }
        if (err) *err = m_lastError;
        return false;
    }
    // v3.19.0（strict-backend）：内核创建统一走 makeKernel。
    //   诊断/测试开关 SLIME_GPU_DISABLE_KERNELS=a,b,c：本次初始化不创建列出的内核，
    //   用于端到端验证「缺必需内核时 selfCheck 必须失败并指出内核名」。默认不设置。
    //   除两个历史主内核（scan_java_slime / scan_bedrock_slime）在 init 阶段必须成功外，
    //   其余内核允许 init 先成功（便于诊断缺哪个），由 selfCheck 逐一强制要求。
    const auto makeKernel = [&](const char* name) -> cl_kernel {
        if (envDisablesKernel(name)) {
            m_lastError = std::string("内核已被 SLIME_GPU_DISABLE_KERNELS 禁用: ") + name;
            return nullptr;
        }
        cl_int krc = CL_SUCCESS;
        cl_kernel k = m_impl->api.pfnCreateKernel(m_impl->program, name, &krc);
        if (!k || krc != CL_SUCCESS) {
            if (k) m_impl->api.pfnReleaseKernel(k);
            m_lastError = std::string("clCreateKernel(") + name + ") 失败: " + clErrorText(krc);
            return nullptr;
        }
        return k;
    };
    m_impl->kJava = makeKernel("scan_java_slime");
    if (!m_impl->kJava) {
        if (err) *err = m_lastError;
        return false;
    }
    // v3.7.3：打包字内核
    m_impl->kJavaWords = makeKernel("scan_java_words");
    // v3.16.x 原型：相位复用打包字内核
    m_impl->kJavaWordsPhase4 = makeKernel("scan_java_words_phase4");
    m_impl->kJavaWordsPhase8 = makeKernel("scan_java_words_phase8");
    m_impl->kJavaWordsPhase15 = makeKernel("scan_java_words_phase15");
    m_impl->kBedrockWords = makeKernel("scan_bedrock_words");
    m_impl->kAnnulus = makeKernel("annulus_cov");
    m_impl->kDensityStream = makeKernel("density_stream");
    m_impl->kDensityStreamH1 = makeKernel("density_stream_h1");
    // v3.16.x：H1 相位复用 fill/stage（生产 g=15 分块预筛会用 packed fillc15+stagec15）
    m_impl->kH1PhaseFill1 = makeKernel("dens_h1_phase_fill1");
    m_impl->kH1PhaseFill15 = makeKernel("dens_h1_phase_fill15");
    m_impl->kH1PhaseStage1 = makeKernel("dens_h1_phase_stage1");
    m_impl->kH1PhaseStage15 = makeKernel("dens_h1_phase_stage15");
    m_impl->kH1PhaseStage15Fast = makeKernel("dens_h1_phase_stage15fast");
    // v3.19.0：修正内核符号名拼写（.cl 中 DENS_H1P_DEFINE_STAGE_C(15,15) 生成
    // dens_h1_phase_stagec15；旧代码误写 stage15c，导致 packed fill 路径恒不可用）。
    m_impl->kH1PhaseStage15C = makeKernel("dens_h1_phase_stagec15");
    m_impl->kH1PhaseFill15C = makeKernel("dens_h1_phase_fillc15");
    m_impl->kH1PackCompact = makeKernel("pack_h1_compact");
    m_impl->kPatternStream = makeKernel("pattern_stream");
    m_impl->kSampleRing = makeKernel("sample_ring_scores");
    m_impl->kSampleRingWeighted = makeKernel("sample_ring_scores_weighted");
    m_impl->kWindowScores = makeKernel("window_scores");
    m_impl->kMultiFarmTopK = makeKernel("multi_farm_top_candidates");
    m_impl->kFastEval = makeKernel("fast_eval_positions");
    m_impl->kMultiFarmMicroPrefixRows = makeKernel("multi_farm_micro_prefix_rows");
    m_impl->kMultiFarmMicroPrefixCols = makeKernel("multi_farm_micro_prefix_cols");
    m_impl->kMultiFarmLocalSearch = makeKernel("multi_farm_local_search");
    m_impl->kBedrock = makeKernel("scan_bedrock_slime");
    if (!m_impl->kBedrock) {
        if (err) *err = m_lastError;
        return false;
    }
    // v3.19.x（strict-biome）：独立编译群系权重 program。失败不阻止主 program
    // 初始化（其余 GPU 内核仍可用）；selfCheck 会因缺 kernel / fp64 而失败，
    // 带权重的严格任务因此不会启动（不静默回退 CPU）。
    {
        std::string biomeErr;
        if (!buildBiomeProgram(&biomeErr)) {
            m_impl->biomeBuildError = biomeErr;
            if (dbgEnv()) std::fprintf(stderr, "[gpu-dbg] biome program unavailable: %s\n", biomeErr.c_str());
        }
    }
    // v3.3.1：GPU 密度匹配内核开发已暂停（代码移至 src/gpu/experimental/，作为 v3.4.0 起点），
    // 本模块只保留扫描内核；密度匹配恒走 CPU 路径（引擎侧接口默认返回 false）。
    return true;
}

// v3.19.x（strict-biome）：编译独立的 biome_weights_grid 程序。
// 需要 cl_khr_fp64；缺失/编译失败时仅记录 biomeBuildError（不使主会话失败）。
bool GpuSession::buildBiomeProgram(std::string* err)
{
    auto fail = [&](const std::string& why) {
        m_impl->biomeBuildError = why;
        if (err) *err = why;
        return false;
    };
    if (!m_impl) return false;
    if (m_impl->kBiomeWeights) return true;
    if (m_device.extensions.find("cl_khr_fp64") == std::string::npos) {
        return fail("设备不支持 cl_khr_fp64（GPU 群系权重需要双精度）");
    }
    // 与主 program 的 makeKernel 相同的诊断开关：自检必须能验证「缺
    // biome_weights_grid 时失败并点名」。
    if (envDisablesKernel("biome_weights_grid"))
        return fail("内核已被 SLIME_GPU_DISABLE_KERNELS 禁用: biome_weights_grid");
    cl_int rc = CL_SUCCESS;
    const char* src = kBiomeKernelSource;
    const size_t srcLen = std::strlen(src);
    cl_program prog = m_impl->api.pfnCreateProgramWithSource(m_impl->ctx, 1, &src, &srcLen, &rc);
    if (!prog || rc != CL_SUCCESS) {
        return fail(std::string("群系权重 program clCreateProgramWithSource 失败: ") + clErrorText(rc));
    }
    // 与主 program 相同的默认构建选项（AMD 默认 OpenCL C 2.0；CL1.2 也可编译本 kernel）。
    // FP_CONTRACT OFF 写在 kernel 源码中，用于跨厂商逐位 parity。
    rc = m_impl->api.pfnBuildProgram(prog, 1, &m_impl->device, nullptr, nullptr, nullptr);
    const std::string log = buildLog(m_impl->api, prog, m_impl->device);
    if (rc != CL_SUCCESS) {
        std::string why = std::string("群系权重内核编译失败: ") + clErrorText(rc);
        if (!log.empty()) why += "\n--- biome build log ---\n" + log;
        m_impl->api.pfnReleaseProgram(prog);
        return fail(why);
    }
    cl_kernel k = nullptr;
    rc = CL_SUCCESS;
    k = m_impl->api.pfnCreateKernel(prog, "biome_weights_grid", &rc);
    if (!k || rc != CL_SUCCESS) {
        if (k) m_impl->api.pfnReleaseKernel(k);
        m_impl->api.pfnReleaseProgram(prog);
        return fail(std::string("clCreateKernel(biome_weights_grid) 失败: ") + clErrorText(rc));
    }
    m_impl->biomeProgram = prog;
    m_impl->kBiomeWeights = k;
    m_impl->biomeBuildError.clear();
    if (err) err->clear();
    return true;
}

bool GpuSession::ensureOutBuffer(size_t bytes, std::string* err)
{
    if (m_impl->outCap >= bytes && m_impl->outBuf) return true;
    if (m_impl->outBuf) {
        m_impl->api.pfnReleaseMemObject(m_impl->outBuf);
        m_impl->outBuf = nullptr;
        m_impl->outCap = 0;
    }
    cl_int rc = CL_SUCCESS;
    m_impl->outBuf = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_WRITE, bytes, nullptr, &rc);
    if (!m_impl->outBuf || rc != CL_SUCCESS) {
        m_lastError = std::string("clCreateBuffer 失败: ") + clErrorText(rc);
        if (err) *err = m_lastError;
        return false;
    }
    m_impl->outCap = bytes;
    return true;
}

bool GpuSession::runScan(int version, int64_t seed, int minX, int minZ, int w, int h,
                         std::vector<uint8_t>& out, std::string* err)
{
    if (!m_ready || !m_impl) {
        m_lastError = "GPU 会话未就绪";
        if (err) *err = m_lastError;
        return false;
    }
    if (w <= 0 || h <= 0) {
        m_lastError = "非法扫描尺寸";
        if (err) *err = m_lastError;
        return false;
    }
    const size_t bytes = static_cast<size_t>(w) * static_cast<size_t>(h);
    std::lock_guard<std::mutex> lock(m_impl->mu); // 引擎多线程（分块路径）并发安全
    if (!ensureOutBuffer(bytes, err)) return false;

    cl_kernel k = (version == 0) ? m_impl->kJava : m_impl->kBedrock;
    cl_int rc = CL_SUCCESS;
    const auto setArg = [&](cl_uint idx, size_t sz, const void* v) {
        rc = m_impl->api.pfnSetKernelArg(k, idx, sz, v);
        return rc == CL_SUCCESS;
    };

    if (version == 0) {
        if (!setArg(0, sizeof(seed), &seed)) goto fail;
        if (!setArg(1, sizeof(minX), &minX)) goto fail;
        if (!setArg(2, sizeof(minZ), &minZ)) goto fail;
        if (!setArg(3, sizeof(w), &w)) goto fail;
        if (!setArg(4, sizeof(h), &h)) goto fail;
        if (!setArg(5, sizeof(cl_mem), &m_impl->outBuf)) goto fail;
    } else {
        if (!setArg(0, sizeof(minX), &minX)) goto fail;
        if (!setArg(1, sizeof(minZ), &minZ)) goto fail;
        if (!setArg(2, sizeof(w), &w)) goto fail;
        if (!setArg(3, sizeof(h), &h)) goto fail;
        if (!setArg(4, sizeof(cl_mem), &m_impl->outBuf)) goto fail;
    }

    {
        size_t global = bytes;
        rc = m_impl->api.pfnEnqueueNDRangeKernel(m_impl->queue, k, 1, nullptr, &global, nullptr,
                                                 0, nullptr, nullptr);
        if (rc != CL_SUCCESS) {
            m_lastError = std::string("clEnqueueNDRangeKernel 失败: ") + clErrorText(rc);
            if (err) *err = m_lastError;
            return false;
        }
        rc = m_impl->api.pfnFinish(m_impl->queue);
        if (rc != CL_SUCCESS) {
            m_lastError = std::string("clFinish 失败: ") + clErrorText(rc);
            if (err) *err = m_lastError;
            return false;
        }
        out.resize(bytes);
        rc = m_impl->api.pfnEnqueueReadBuffer(m_impl->queue, m_impl->outBuf, CL_TRUE, 0, bytes,
                                              out.data(), 0, nullptr, nullptr);
        if (rc != CL_SUCCESS) {
            m_lastError = std::string("clEnqueueReadBuffer 失败: ") + clErrorText(rc);
            if (err) *err = m_lastError;
            return false;
        }
    }
    return true;

fail:
    m_lastError = std::string("clSetKernelArg 失败: ") + clErrorText(rc);
    if (err) *err = m_lastError;
    return false;
}

bool GpuSession::scanJava(int64_t worldSeed, int minX, int minZ, int w, int h,
                          std::vector<uint8_t>& out, std::string* err)
{
    return runScan(0, worldSeed, minX, minZ, w, h, out, err);
}

namespace {
// v3.7.5：打包字内核的本地工作组大小。传 nullptr 让驱动自选往往拿不到最优占用率，
//   这里默认 64（所有 OpenCL 1.2 设备都支持），可用 SLIME_GPU_LOCAL 覆盖做 A/B。
size_t wordsLocalSize() noexcept
{
    static const size_t v = [] {
        const char* e = std::getenv("SLIME_GPU_LOCAL");
        const int n = (e && *e) ? std::atoi(e) : 64;
        return static_cast<size_t>(n > 0 ? n : 64);
    }();
    return v;
}
} // namespace

bool GpuSession::scanJavaWords(int64_t worldSeed, int minX, int minZ, int w, int h,
                               std::vector<uint64_t>& out, std::string* err)
{
    if (!m_ready || !m_impl) {
        m_lastError = "GPU 会话未就绪";
        if (err) *err = m_lastError;
        return false;
    }
    if (!m_impl->kJavaWords) {
        m_lastError = "打包字内核不可用";
        if (err) *err = m_lastError;
        return false;
    }
    if (w <= 0 || h <= 0) {
        m_lastError = "非法扫描尺寸";
        if (err) *err = m_lastError;
        return false;
    }
    const int wpr = (w + 63) / 64;
    const size_t words = static_cast<size_t>(wpr) * static_cast<size_t>(h);
    const size_t bytes = words * sizeof(cl_ulong);
    std::lock_guard<std::mutex> lock(m_impl->mu);
    if (!ensureOutBuffer(bytes, err)) return false;

    cl_kernel k = m_impl->kJavaWords;
    cl_int rc = CL_SUCCESS;
    const auto setArg = [&](cl_uint idx, size_t sz, const void* v) {
        rc = m_impl->api.pfnSetKernelArg(k, idx, sz, v);
        return rc == CL_SUCCESS;
    };
    if (!setArg(0, sizeof(worldSeed), &worldSeed)) goto fail;
    if (!setArg(1, sizeof(minX), &minX)) goto fail;
    if (!setArg(2, sizeof(minZ), &minZ)) goto fail;
    if (!setArg(3, sizeof(w), &w)) goto fail;
    if (!setArg(4, sizeof(h), &h)) goto fail;
    if (!setArg(5, sizeof(wpr), &wpr)) goto fail;
    if (!setArg(6, sizeof(cl_mem), &m_impl->outBuf)) goto fail;
    {
        size_t global = words;
        const size_t local = wordsLocalSize();
        rc = m_impl->api.pfnEnqueueNDRangeKernel(m_impl->queue, k, 1, nullptr, &global,
                                                 (local > 0 && global % local == 0) ? &local : nullptr,
                                                 0, nullptr, nullptr);
        if (rc != CL_SUCCESS) goto fail;
        out.resize(words);
        rc = m_impl->api.pfnEnqueueReadBuffer(m_impl->queue, m_impl->outBuf, CL_TRUE, 0, bytes,
                                              out.data(), 0, nullptr, nullptr);
        if (rc != CL_SUCCESS) goto fail;
    }
    return true;
fail:
    m_lastError = std::string("打包字扫描失败: ") + clErrorText(rc);
    if (err) *err = m_lastError;
    return false;
}

namespace {
// v3.16.x 相位复用原型开关：默认关闭，只有显式 SLIME_GPU_PHASE_WORDS=1 才走相位内核。
// 不复用 static 缓存，便于探针在一次进程内做开/关 A-B。
bool phaseWordsEnvEnabled()
{
    const char* e = std::getenv("SLIME_GPU_PHASE_WORDS");
    return e && e[0] == '1' && e[1] == '\0';
}
// 诊断用：SLIME_GPU_PHASE_NO_RARE=1 时跳过 host rare-hit OR 修正，验证修正确实必要。
bool phaseWordsRareDisabled()
{
    const char* e = std::getenv("SLIME_GPU_PHASE_NO_RARE");
    return e && e[0] == '1' && e[1] == '\0';
}
constexpr int64_t kPhaseStride = 131072; // 2^17
constexpr int64_t kI32Min = -2147483648LL;
constexpr int64_t kI32Max = 2147483647LL;
} // namespace

// v3.16.x 原型：X/Z 相位复用打包字填充（默认关闭）。
// 详见 GpuSession.h 注释与 slime_kernel.cl 中 scan_java_words_phase* 的推导说明。
bool GpuSession::scanJavaWordsPhase(int64_t worldSeed, int baseX, int baseZ, int tileW, int tileH,
                                    int nBand, std::vector<uint64_t>& out, std::string* err)
{
    out.clear();
    const auto failMsg = [&](const char* what) {
        m_lastError = what;
        if (err) *err = m_lastError;
        return false;
    };
    if (!m_ready || !m_impl) return failMsg("GPU 会话未就绪");
    if (!phaseWordsEnvEnabled()) {
        return failMsg("相位复用字内核未启用（需 SLIME_GPU_PHASE_WORDS=1）");
    }
    cl_kernel k = nullptr;
    switch (nBand) {
    case 4: k = m_impl->kJavaWordsPhase4; break;
    case 8: k = m_impl->kJavaWordsPhase8; break;
    case 15: k = m_impl->kJavaWordsPhase15; break;
    default: break;
    }
    if (!k) return failMsg("相位复用字内核不可用（nBand 只支持 4/8/15）");
    if (tileW <= 0 || tileH <= 0) return failMsg("非法相位 tile 尺寸");
    const int wpr = (tileW + 63) / 64;

    // 几何/整数边界校验：kernel 与旧内核都用 int32 区块坐标，故 2 相位 + nBand 带
    // 展开后的全部坐标必须落在 int32 内（尾 word 的越界位也要能安全计算）。
    const int64_t maxChunkX =
        static_cast<int64_t>(baseX) + kPhaseStride + static_cast<int64_t>(wpr) * 64;
    const int64_t maxChunkZ = static_cast<int64_t>(baseZ) +
                              static_cast<int64_t>(nBand - 1) * kPhaseStride + tileH;
    if (static_cast<int64_t>(baseX) < kI32Min || static_cast<int64_t>(baseZ) < kI32Min ||
        maxChunkX > kI32Max || maxChunkZ > kI32Max) {
        return failMsg("相位 tile 坐标/尺寸超出 int32 或几何不受支持");
    }

    const size_t planeWords = static_cast<size_t>(wpr) * static_cast<size_t>(tileH);
    const size_t words = planeWords * static_cast<size_t>(2 * nBand);
    if (planeWords == 0 || words / planeWords != static_cast<size_t>(2 * nBand)) {
        return failMsg("相位 tile 输出尺寸溢出");
    }
    const size_t uintCount = words * 2; // 每个 ulong 由 [lo32, hi32] 两个 uint 交错存放
    if (uintCount / 2 != words) return failMsg("相位 tile 输出尺寸溢出");
    const size_t bytes = uintCount * sizeof(cl_uint);

    std::vector<uint32_t> raw;
    double tKernel = 0.0, tRead = 0.0, tMerge = 0.0;
    const bool phaseTiming = [] {
        const char* e = std::getenv("SLIME_GPU_PHASE_TIMING");
        return e && e[0] == '1';
    }();
    // device 端每个 ulong word 由两次 uint 写入 [lo32, hi32] 构成；在小端设备/小端 host 上
    // 这正是 ulong 的字节布局，可直接回读到 vector<uint64_t>（省掉 ~9ms 级 host 合并）。
    // 其它字节序回退到 uint 缓冲 + 合并（目前产品只面向 Windows/x64 + 小端 GPU）。
    constexpr bool kLittleEndian = (std::endian::native == std::endian::little);
    {
        std::lock_guard<std::mutex> lock(m_impl->mu);
        if (!ensureOutBuffer(bytes, err)) return false;
        cl_int rc = CL_SUCCESS;
        const auto failScan = [&](cl_int code) {
            m_lastError = std::string("相位复用字扫描失败: ") + clErrorText(code);
            if (err) *err = m_lastError;
            return false;
        };
        const auto setArg = [&](cl_uint idx, size_t sz, const void* v) {
            rc = m_impl->api.pfnSetKernelArg(k, idx, sz, v);
            return rc == CL_SUCCESS;
        };
        static const size_t kLocal64 = 64; // 常规工作组大小
        if (!setArg(0, sizeof(worldSeed), &worldSeed)) return failScan(rc);
        if (!setArg(1, sizeof(baseX), &baseX)) return failScan(rc);
        if (!setArg(2, sizeof(baseZ), &baseZ)) return failScan(rc);
        if (!setArg(3, sizeof(tileH), &tileH)) return failScan(rc);
        if (!setArg(4, sizeof(wpr), &wpr)) return failScan(rc);
        if (!setArg(5, sizeof(cl_mem), &m_impl->outBuf)) return failScan(rc);
        const size_t global = 2u * planeWords; // 2 halves x (2 x-phases 合并) x tileH x wpr
        out.resize(words);
        if (!kLittleEndian) raw.resize(uintCount);
        const auto t0 = std::chrono::steady_clock::now();
        rc = m_impl->api.pfnEnqueueNDRangeKernel(
            m_impl->queue, k, 1, nullptr, &global,
            (global % kLocal64 == 0u) ? &kLocal64 : nullptr, 0, nullptr, nullptr);
        if (rc != CL_SUCCESS) return failScan(rc);
        if (phaseTiming) {
            rc = m_impl->api.pfnFinish(m_impl->queue);
            if (rc != CL_SUCCESS) return failScan(rc);
            tKernel = std::chrono::duration<double, std::milli>(
                          std::chrono::steady_clock::now() - t0)
                          .count();
        }
        const auto t1 = std::chrono::steady_clock::now();
        rc = m_impl->api.pfnEnqueueReadBuffer(
            m_impl->queue, m_impl->outBuf, CL_TRUE, 0, bytes,
            kLittleEndian ? static_cast<void*>(out.data()) : static_cast<void*>(raw.data()), 0,
            nullptr, nullptr);
        if (rc != CL_SUCCESS) return failScan(rc);
        tRead = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - t1)
                    .count();
    }
    // 大端回退：合成 ulong（低 32 位 = 段内 x 偏移 0..31，高 32 位 = 32..63）。
    if (!kLittleEndian) {
        const auto tm0 = std::chrono::steady_clock::now();
        out.resize(words);
        for (size_t i = 0; i < words; ++i) {
            out[i] = static_cast<uint64_t>(raw[2 * i]) |
                     (static_cast<uint64_t>(raw[2 * i + 1]) << 32);
        }
        tMerge = std::chrono::duration<double, std::milli>(
                     std::chrono::steady_clock::now() - tm0)
                     .count();
    }
    if (phaseTiming) {
        std::fprintf(stderr,
                     "[phase-timing] words=%zu kernel=%.3f ms read=%.3f ms merge=%.3f ms\n", words,
                     tKernel, tRead, tMerge);
    }

    // rare-rejection 修正：首抽 bits>=2147483640 的稀有态内核输出 0（相位一乘测试阈值
    // 天然排除），其中经 Java 重抽最终命中的坐标必须 OR 回来。逐平面求 rare hit 坐标。
    if (!phaseWordsRareDisabled()) {
        for (int k2 = 0; k2 < 2; ++k2) {
            for (int b = 0; b < nBand; ++b) {
                const int32_t planeMinX = static_cast<int32_t>(
                    static_cast<int64_t>(baseX) + static_cast<int64_t>(k2) * kPhaseStride);
                const int32_t planeMinZ = static_cast<int32_t>(
                    static_cast<int64_t>(baseZ) + static_cast<int64_t>(b) * kPhaseStride);
                const int32_t planeMaxX = static_cast<int32_t>(planeMinX + tileW - 1);
                const int32_t planeMaxZ = static_cast<int32_t>(planeMinZ + tileH - 1);
                const auto rareHits =
                    slime::findJavaRareHits(worldSeed, planeMinX, planeMaxX, planeMinZ, planeMaxZ);
                if (rareHits.empty()) continue;
                uint64_t* planeWordsPtr =
                    out.data() + (static_cast<size_t>(k2) * static_cast<size_t>(nBand) +
                                  static_cast<size_t>(b)) * planeWords;
                for (const auto& hit : rareHits) {
                    const int64_t ix = static_cast<int64_t>(hit.x) - planeMinX;
                    const int64_t iz = static_cast<int64_t>(hit.z) - planeMinZ;
                    if (ix < 0 || ix >= tileW || iz < 0 || iz >= tileH) continue;
                    planeWordsPtr[static_cast<size_t>(iz) * static_cast<size_t>(wpr) +
                                  static_cast<size_t>(ix >> 6)] |=
                        1ULL << (static_cast<unsigned>(ix) & 63u);
                }
            }
        }
    }
    return true;
}

// ================= v3.16.x H1 相位复用分组原型（默认关闭） =================
// 详见 slime_kernel.cl 中 dens_h1_phase_fill*/dens_h1_phase_stage* 的推导说明，
// 以及 GpuSession.h H1PhaseParams 的几何描述。
// 与 scanJavaWordsPhase 一样，只是独立原型 + 显式覆盖几何；不改变默认路径。
namespace {
constexpr int kH1PStride = 256;          // 锚点 tile 网格步长（2^17 % 256 == 0）
constexpr int kH1P = 131072;             // 相位步长 2^17
constexpr int kH1PBmw = 272;             // bitmap 列数（锚点 256 + 右侧 14 halo + 2 对齐）
constexpr int kH1PBmh = 270;             // bitmap 行数（锚点 256 + 下侧 14 halo）
constexpr int kH1PWords = 9;             // ceil(272/32)
constexpr int kH1PPlaneWords = kH1PBmh * kH1PWords;   // 2430

bool h1PhaseEnvOn()
{
    const char* e = std::getenv("SLIME_RING_H1_PHASE");
    return e && e[0] == '1' && e[1] == '\0';
}
bool h1PhaseEnvOff()
{
    const char* e = std::getenv("SLIME_RING_H1_PHASE");
    return e && e[0] == '0' && e[1] == '\0';
}
bool h1PhaseAutoAmd()
{
    const char* e = std::getenv("SLIME_RING_H1_PHASE");
    if (e && e[0] && std::strcmp(e, "auto") != 0) return false;
    // 只在明确 AMD 厂商字符串上自动启用；NVIDIA/Intel 等保持 opt-in。
    return g_h1PhaseVendorIsAmd;
}
bool h1PhaseRareDisabled()
{
    const char* e = std::getenv("SLIME_H1_PHASE_NO_RARE");
    return e && e[0] == '1' && e[1] == '\0';
}
bool h1PhaseTimingEnabled()
{
    const char* e = std::getenv("SLIME_H1_PHASE_TIMING");
    return e && e[0] == '1';
}
bool h1PhaseDispatchDbg()
{
    const char* e = std::getenv("SLIME_H1_PHASE_DISPATCH");
    return e && e[0] == '1';
}
// v3.16.x：2P×15P group 覆盖的“需要 tile / 实际填充 tile”效率估算。
//   tilesX/Z = ceil(锚点跨度 / 256)；每 x 覆盖块最多需要 512 个 gi（2 相位）……
//   实际填充量 = Σx 块需要 gi × Σz 块需要 gj × 30 平面。
double h1PhaseCoverageEfficiencyImpl(int axMin, int axMax, int azMin, int azMax)
{
    if (axMax < axMin || azMax < azMin) return 0.0;
    const int64_t spanX = static_cast<int64_t>(axMax) - axMin + 1;
    const int64_t spanZ = static_cast<int64_t>(azMax) - azMin + 1;
    const int64_t tilesX = (spanX + kH1PStride - 1) / kH1PStride;
    const int64_t tilesZ = (spanZ + kH1PStride - 1) / kH1PStride;
    if (tilesX <= 0 || tilesZ <= 0) return 0.0;
    const int64_t blocksX = (tilesX + 1023) / 1024;
    const int64_t blocksZ = (tilesZ + 7679) / 7680;
    int64_t giSum = 0, gjSum = 0;
    for (int64_t bx = 0; bx < blocksX; ++bx) {
        const int64_t rem = tilesX - bx * 1024;
        giSum += (rem < 512) ? rem : 512;
    }
    for (int64_t bz = 0; bz < blocksZ; ++bz) {
        const int64_t rem = tilesZ - bz * 7680;
        gjSum += (rem < 512) ? rem : 512;
    }
    const int64_t groups = giSum * gjSum;
    const int64_t filled = groups * 30;
    const int64_t needed = tilesX * tilesZ;
    if (filled <= 0) return 0.0;
    return static_cast<double>(needed) / static_cast<double>(filled);
}
double h1PhaseMinEffImpl()
{
    const char* e = std::getenv("SLIME_H1_PHASE_MIN_EFF");
    if (!e) return 0.5;
    char* end = nullptr;
    const double v = std::strtod(e, &end);
    if (end == e || !(v >= 0.0)) return 0.5;
    return v;
}
int h1PhaseBatchGroupsCap()
{
    const char* e = std::getenv("SLIME_H1_PHASE_BATCH");
    int v = e ? std::atoi(e) : 256;
    if (v < 1) v = 1;
    if (v > 1024) v = 1024;
    return v;
}
struct alignas(16) H1PRareEntry {
    cl_int group = 0;
    cl_int plane = 0;
    cl_int rowWords = 0;   // oz * 9 + (ox >> 5)
    cl_int mask = 0;       // 1u << (ox & 31)
};
struct RareHit {
    int x = 0;
    int z = 0;
};
// 每进程只打印一次相位路径选择结果（stderr），便于 hash/bench 日志留痕。
void logH1PhaseOnce(bool active, const char* reason)
{
    static std::atomic<bool> logged{ false };
    if (logged.exchange(true)) return;
    if (active) {
        std::fprintf(stderr, "[gpu] H1 生产路径使用相位内核（AMD 自动 / 显式开启）");
        std::fprintf(stderr, "(2P×15P group 覆盖，小批派发)\n");
    } else {
        std::fprintf(stderr, "[gpu] SLIME_RING_H1_PHASE 未生效（%s），H1 回退旧内核\n",
                     reason ? reason : "unknown");
    }
}
} // namespace

bool GpuSession::h1PhaseEnvEnabled()
{
    return h1PhaseEnvOn();
}
void GpuSession::setH1PhaseThreadOverride(int mode)
{
    g_h1PhaseThreadOverride = (mode > 0) ? 1 : (mode < 0 ? -1 : 0);
}
bool GpuSession::h1PhaseProductionEnabled() const
{
    if (g_h1PhaseThreadOverride != 0) return g_h1PhaseThreadOverride > 0;
    if (h1PhaseEnvOff()) return false;
    if (h1PhaseEnvOn()) return true;
    return h1PhaseAutoAmd();
}
double GpuSession::h1PhaseMinEfficiency()
{
    return h1PhaseMinEffImpl();
}
double GpuSession::h1PhaseCoverageEfficiency(int axMin, int axMax, int azMin, int azMax)
{
    return h1PhaseCoverageEfficiencyImpl(axMin, axMax, azMin, azMax);
}

bool GpuSession::h1PhaseGroups(const H1PhaseParams& p, std::vector<WindowCountHit>& out,
                               uint32_t* outTotal, std::string* err,
                               std::vector<uint32_t>* outBitmap)
{
    out.clear();
    if (outTotal) *outTotal = 0;
    if (outBitmap) outBitmap->clear();
    const auto fail = [&](const std::string& what) {
        m_lastError = what;
        if (err) *err = what;
        return false;
    };
    if (!m_ready || !m_impl) return fail("GPU 会话未就绪");
    if (!h1PhaseProductionEnabled()) return fail("H1 相位内核未启用（需 SLIME_RING_H1_PHASE=1）");
    if (p.groupsX < 1 || p.groupsZ < 1) return fail("H1 相位 group 数非法");
    if (p.thr < 1 || p.thr > 225) return fail("H1 相位窗口阈值非法（1..225，g=15）");
    if (p.maxHits == 0) return fail("H1 相位 maxHits 为 0");
    if (p.axMin > p.axMax || p.azMin > p.azMax) return fail("H1 相位锚点过滤范围非法");
    cl_kernel kFill = nullptr;
    cl_kernel kStage = nullptr;
    switch (p.nBand) {
    case 1: kFill = m_impl->kH1PhaseFill1; kStage = m_impl->kH1PhaseStage1; break;
    case 15: {
        kFill = m_impl->kH1PhaseFill15;
        // fast-stage 原型存在已知命中多重集 bug；无论环境变量如何都只用 classic stage。
        kStage = m_impl->kH1PhaseStage15;
        break;
    }
    default: break;
    }
    if (!kFill || !kStage) return fail("H1 相位内核不可用（nBand 仅支持 1/15）");

    // 几何/整数边界：fill/stage 内核用 int32 计算任一平面 tile 的 originX/originZ 与
    // bitmap 末列/末行；这里对所有平面统一校验（含 kP/bP 偏移与 halo）。
    const int64_t spanX = static_cast<int64_t>(p.groupsX - 1) * kH1PStride + kH1PBmw - 1;
    const int64_t spanZ = static_cast<int64_t>(p.groupsZ - 1) * kH1PStride + kH1PBmh - 1;
    for (int k = 0; k < 2; ++k) {
        for (int b = 0; b < p.nBand; ++b) {
            const int64_t ox0 = static_cast<int64_t>(p.baseX) + static_cast<int64_t>(k) * kH1P;
            const int64_t oz0 = static_cast<int64_t>(p.baseZ) + static_cast<int64_t>(b) * kH1P;
            if (ox0 < kI32Min || oz0 < kI32Min || ox0 + spanX > kI32Max || oz0 + spanZ > kI32Max) {
                return fail("H1 相位 tile 坐标超出 int32 或几何不受支持");
            }
        }
    }

    const int planesPerGroup = 2 * p.nBand;
    const int64_t totalGroups = static_cast<int64_t>(p.groupsX) * static_cast<int64_t>(p.groupsZ);
    const int64_t planeWords = kH1PPlaneWords;
    const int64_t words = totalGroups * planesPerGroup * planeWords;
    if (words <= 0 || words > (int64_t{1} << 31)) return fail("H1 相位 bitmap 尺寸溢出");
    const size_t bitmapBytes = static_cast<size_t>(words) * sizeof(uint32_t);
    if (bitmapBytes > 4ULL * 1024 * 1024 * 1024 ||
        static_cast<uint64_t>(bitmapBytes) > m_device.maxMemAllocBytes) {
        return fail("H1 相位 bitmap 超出单次分配上限（group 数过多）");
    }

    const bool timing = h1PhaseTimingEnabled();
    const bool rareEnabled = !h1PhaseRareDisabled();
    using Clock = std::chrono::steady_clock;
    const auto tEnter = Clock::now();
    std::vector<H1PRareEntry> rareHost;
    double rareMs = 0.0;
    if (rareEnabled) {
        const auto tr0 = Clock::now();
        const int32_t xBase = static_cast<int32_t>(p.baseX);
        const int32_t zBase = static_cast<int32_t>(p.baseZ);
        for (int k = 0; k < 2; ++k) {
            for (int b = 0; b < p.nBand; ++b) {
                const int64_t x0 = static_cast<int64_t>(xBase) + static_cast<int64_t>(k) * kH1P;
                const int64_t z0 = static_cast<int64_t>(zBase) + static_cast<int64_t>(b) * kH1P;
                const int32_t minX = static_cast<int32_t>(x0);
                const int32_t maxX = static_cast<int32_t>(x0 + spanX);
                const int32_t minZ = static_cast<int32_t>(z0);
                const int32_t maxZ = static_cast<int32_t>(z0 + spanZ);
                const int plane = k * p.nBand + b;
                const auto hits = slime::findJavaRareHits(p.worldSeed, minX, maxX, minZ, maxZ);
                for (const auto& hit : hits) {
                    const int64_t rx = static_cast<int64_t>(hit.x) - x0;
                    const int64_t rz = static_cast<int64_t>(hit.z) - z0;
                    if (rx < 0 || rz < 0 || rx > spanX || rz > spanZ) continue;
                    // 一个坐标可能同时落在相邻 tile 的 anchor 区/bitmap halo；全部 OR 上。
                    for (int dgx = 0; dgx < 2; ++dgx) {
                        const int64_t gx = rx / kH1PStride - dgx;
                        if (gx < 0 || gx >= p.groupsX) continue;
                        const int64_t ox = rx - gx * kH1PStride;
                        if (ox < 0 || ox >= kH1PBmw) continue;
                        for (int dgz = 0; dgz < 2; ++dgz) {
                            const int64_t gz = rz / kH1PStride - dgz;
                            if (gz < 0 || gz >= p.groupsZ) continue;
                            const int64_t oz = rz - gz * kH1PStride;
                            if (oz < 0 || oz >= kH1PBmh) continue;
                            H1PRareEntry e;
                            e.group = static_cast<cl_int>(gz * p.groupsX + gx);
                            e.plane = plane;
                            e.rowWords = static_cast<cl_int>(oz * kH1PWords + (ox >> 5));
                            e.mask = static_cast<cl_int>(uint32_t{1} << (static_cast<unsigned>(ox) & 31u));
                            rareHost.push_back(e);
                        }
                    }
                }
            }
        }
        rareMs = std::chrono::duration<double, std::milli>(Clock::now() - tr0).count();
    }

    std::lock_guard<std::mutex> lock(m_impl->mu);
    cl_int rc = CL_SUCCESS;
    const auto tAlloc0 = Clock::now();
    const auto releaseAll = [&](cl_mem a, cl_mem b, cl_mem c, cl_mem d, cl_mem e, cl_mem f) {
        for (cl_mem m : { a, b, c, d, e, f }) {
            if (m) m_impl->api.pfnReleaseMemObject(m);
        }
    };
    cl_mem dBitmap = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_WRITE, bitmapBytes, nullptr, &rc);
    cl_mem dHits = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_WRITE_ONLY,
                                               static_cast<size_t>(p.maxHits) * sizeof(cl_int2), nullptr, &rc);
    cl_mem dCounts = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_WRITE_ONLY,
                                                 static_cast<size_t>(p.maxHits) * sizeof(cl_uchar), nullptr, &rc);
    cl_mem dCounter = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_WRITE, sizeof(cl_uint), nullptr, &rc);
    cl_mem dHist = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_WRITE, 1024 * sizeof(cl_uint), nullptr,
                                               &rc);
    cl_mem dRare = nullptr;
    if (!rareHost.empty()) {
        dRare = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR,
                                            rareHost.size() * sizeof(H1PRareEntry), rareHost.data(), &rc);
        if (!dRare) rc = CL_OUT_OF_RESOURCES;
    }
    if (!dBitmap || !dHits || !dCounts || !dCounter || !dHist || (!rareHost.empty() && !dRare)) {
        releaseAll(dBitmap, dHits, dCounts, dCounter, dHist, dRare);
        return fail("H1 相位缓冲区创建失败");
    }
    const auto tAlloc1 = Clock::now();
    const auto setArg = [&](cl_kernel k, cl_uint idx, size_t sz, const void* v) {
        rc = m_impl->api.pfnSetKernelArg(k, idx, sz, v);
        return rc == CL_SUCCESS;
    };
    // ① fill 内核：每 work-item 一个 (group,row,word)
    const int64_t totalTasks = totalGroups * planeWords;
    const size_t fillLocal = 64;
    const size_t fillGlobal = static_cast<size_t>(
        ((totalTasks + static_cast<int64_t>(fillLocal) - 1) / static_cast<int64_t>(fillLocal)) *
        static_cast<int64_t>(fillLocal));
    bool ok = setArg(kFill, 0, sizeof(p.worldSeed), &p.worldSeed) &&
              setArg(kFill, 1, sizeof(p.baseX), &p.baseX) &&
              setArg(kFill, 2, sizeof(p.baseZ), &p.baseZ) &&
              setArg(kFill, 3, sizeof(p.groupsX), &p.groupsX) &&
              setArg(kFill, 4, sizeof(p.groupsZ), &p.groupsZ) &&
              setArg(kFill, 5, sizeof(cl_mem), &dBitmap);
    const auto tFill0 = Clock::now();
    if (ok) {
        ok = m_impl->api.pfnEnqueueNDRangeKernel(m_impl->queue, kFill, 1, nullptr, &fillGlobal, &fillLocal, 0,
                                                 nullptr, nullptr) == CL_SUCCESS;
    }
    double fillMs = 0.0;
    if (ok && timing) {
        ok = m_impl->api.pfnFinish(m_impl->queue) == CL_SUCCESS;
        fillMs = std::chrono::duration<double, std::milli>(Clock::now() - tFill0).count();
    }
    if (!ok) {
        releaseAll(dBitmap, dHits, dCounts, dCounter, dHist, dRare);
        return fail("H1 相位 fill 内核派发失败");
    }
    // ② 回读 bitmap（探针用）：fill 结果 + host rare 修正如实合并后返回。
    //    注意：阶段内核的 rare 修正是对 LDS 内的副本做的（不改全局 bitmap），所以这里
    //    在 stage 派发前做阻塞回读并由 host 应用同一份 rare 表，得到与 CPU 一致的精确 bitmap。
    if (outBitmap) {
        outBitmap->resize(static_cast<size_t>(words));
        if (m_impl->api.pfnEnqueueReadBuffer(m_impl->queue, dBitmap, CL_TRUE, 0, bitmapBytes,
                                             outBitmap->data(), 0, nullptr, nullptr) != CL_SUCCESS) {
            releaseAll(dBitmap, dHits, dCounts, dCounter, dHist, dRare);
            return fail("H1 相位 bitmap 回读失败");
        }
        for (const auto& e : rareHost) {
            const int64_t plane = static_cast<int64_t>(e.plane);
            if (plane < 0 || plane >= planesPerGroup) continue;
            const size_t idx = (static_cast<size_t>(e.group) * static_cast<size_t>(planesPerGroup) +
                                static_cast<size_t>(plane)) *
                                   static_cast<size_t>(planeWords) +
                               static_cast<size_t>(e.rowWords);
            if (idx < outBitmap->size()) {
                (*outBitmap)[idx] |= static_cast<uint32_t>(static_cast<cl_uint>(e.mask));
            }
        }
    }
    // ③ 阶段 A/B 内核：一个 workgroup 一个 tile；rare 修正位在 barrier 前 OR 进 LDS bitmap
    const uint32_t zeroCounter = 0;
    m_impl->api.pfnEnqueueWriteBuffer(m_impl->queue, dCounter, CL_FALSE, 0, sizeof(zeroCounter), &zeroCounter, 0,
                                       nullptr, nullptr);
    const int64_t totalTiles = totalGroups * planesPerGroup;
    const size_t stageGlobal = static_cast<size_t>(totalTiles) * 256u;
    const size_t stageLocal = 256;
    cl_int rareCount = static_cast<cl_int>(rareHost.size());
    ok = setArg(kStage, 0, sizeof(p.baseX), &p.baseX) &&
         setArg(kStage, 1, sizeof(p.baseZ), &p.baseZ) &&
         setArg(kStage, 2, sizeof(p.groupsX), &p.groupsX) &&
         setArg(kStage, 3, sizeof(p.thr), &p.thr) &&
         setArg(kStage, 4, sizeof(p.axMin), &p.axMin) &&
         setArg(kStage, 5, sizeof(p.axMax), &p.axMax) &&
         setArg(kStage, 6, sizeof(p.azMin), &p.azMin) &&
         setArg(kStage, 7, sizeof(p.azMax), &p.azMax) &&
         setArg(kStage, 8, sizeof(p.maxHits), &p.maxHits) &&
         setArg(kStage, 9, sizeof(cl_mem), &dBitmap) &&
         setArg(kStage, 10, sizeof(cl_mem), &dRare) &&
         setArg(kStage, 11, sizeof(rareCount), &rareCount) &&
         setArg(kStage, 12, sizeof(cl_mem), &dHits) &&
         setArg(kStage, 13, sizeof(cl_mem), &dCounts) &&
         setArg(kStage, 14, sizeof(cl_mem), &dCounter) &&
         setArg(kStage, 15, sizeof(p.mode), &p.mode) &&
         setArg(kStage, 16, sizeof(p.bucketShift), &p.bucketShift) &&
         setArg(kStage, 17, sizeof(p.start2x), &p.start2x) &&
         setArg(kStage, 18, sizeof(p.start2z), &p.start2z) &&
         setArg(kStage, 19, sizeof(p.cutoffD2), &p.cutoffD2) &&
         setArg(kStage, 20, sizeof(cl_mem), &dHist);
    const auto tStage0 = Clock::now();
    if (ok) {
        ok = m_impl->api.pfnEnqueueNDRangeKernel(m_impl->queue, kStage, 1, nullptr, &stageGlobal, &stageLocal, 0,
                                                 nullptr, nullptr) == CL_SUCCESS;
    }
    double stageMs = 0.0;
    if (ok && timing) {
        ok = m_impl->api.pfnFinish(m_impl->queue) == CL_SUCCESS;
        stageMs = std::chrono::duration<double, std::milli>(Clock::now() - tStage0).count();
    }
    if (!ok) {
        releaseAll(dBitmap, dHits, dCounts, dCounter, dHist, dRare);
        return fail("H1 相位阶段 A/B 内核派发失败");
    }
    // ③ 回读计数/命中（与 scanWindowCounts 相同的模式）
    uint32_t total = 0;
    ok = m_impl->api.pfnEnqueueReadBuffer(m_impl->queue, dCounter, CL_TRUE, 0, sizeof(total), &total, 0, nullptr,
                                          nullptr) == CL_SUCCESS;
    uint32_t hist[1024] = { 0 };
    if (ok && p.mode == 0) {
        ok = m_impl->api.pfnEnqueueReadBuffer(m_impl->queue, dHist, CL_TRUE, 0, sizeof(hist), hist, 0, nullptr,
                                              nullptr) == CL_SUCCESS;
    }
    const uint32_t n = ok ? (std::min)(total, p.maxHits) : 0u;
    if (ok && n > 0) {
        std::vector<cl_int2> pos(n);
        std::vector<unsigned char> cnts(n);
        const cl_int r1 = m_impl->api.pfnEnqueueReadBuffer(m_impl->queue, dHits, CL_FALSE, 0,
                                                           n * sizeof(cl_int2), pos.data(), 0, nullptr, nullptr);
        const cl_int r2 = m_impl->api.pfnEnqueueReadBuffer(m_impl->queue, dCounts, CL_FALSE, 0,
                                                           n * sizeof(cl_uchar), cnts.data(), 0, nullptr, nullptr);
        const cl_int r3 = m_impl->api.pfnFinish(m_impl->queue);
        ok = r1 == CL_SUCCESS && r2 == CL_SUCCESS && r3 == CL_SUCCESS;
        if (ok) {
            out.resize(n);
            for (uint32_t i = 0; i < n; ++i) {
                out[i].x = pos[i].s[0];
                out[i].z = pos[i].s[1];
                out[i].count = cnts[i];
            }
        }
    }
    if (outTotal) *outTotal = total;
    releaseAll(dBitmap, dHits, dCounts, dCounter, dHist, dRare);
    if (!ok) return fail("H1 相位结果回读失败");
    if (timing) {
        const double totalMs = std::chrono::duration<double, std::milli>(Clock::now() - tEnter).count();
        const int64_t planeChunks = totalTiles * static_cast<int64_t>(kH1PBmw) * kH1PBmh;
        std::fprintf(stderr,
                     "[h1-phase-timing] groups=%lld planes=%d tiles=%lld plane_chunks=%lld  "
                     "alloc=%.3f fill=%.3f stage=%.3f rare_host=%.3f total=%.3f ms  fill_rate=%.1f Gpc/s\n",
                     static_cast<long long>(totalGroups), planesPerGroup,
                     static_cast<long long>(totalTiles), static_cast<long long>(planeChunks),
                     std::chrono::duration<double, std::milli>(tAlloc1 - tAlloc0).count(), fillMs, stageMs,
                     rareMs, totalMs,
                     fillMs > 0.0 ? static_cast<double>(planeChunks) / fillMs * 1e-6 : 0.0);
    }
    return true;
}

bool GpuSession::h1PhaseScanCounts(int64_t worldSeed, int axMin, int axMax, int azMin, int azMax, int thr,
                                   uint32_t maxHits, int mode, int64_t start2x, int64_t start2z,
                                   int64_t cutoffD2, const std::atomic<bool>& cancel,
                                   H1PhaseScanResult& out, std::string* err)
{
    out = {};
    const auto fail = [&](const std::string& what) {
        m_lastError = what;
        if (err) *err = what;
        return false;
    };
    if (!m_ready || !m_impl) return fail("GPU 会话未就绪");
    if (!h1PhaseProductionEnabled()) return fail("H1 相位路径未启用（需 SLIME_RING_H1_PHASE=1）");
    if (!m_impl->kH1PhaseFill15 || !m_impl->kH1PhaseStage15) return fail("H1 相位内核不可用");
    if (thr < 1 || thr > 225) return fail("H1 相位阈值非法（1..225，g=15）");
    if (maxHits == 0) return fail("H1 相位 maxHits 为 0");
    if (axMin > axMax || azMin > azMax) return fail("H1 相位锚点范围非法");
    const double eff = h1PhaseCoverageEfficiencyImpl(axMin, axMax, azMin, azMax);
    const double minEff = h1PhaseMinEffImpl();
    out.fillEfficiency = eff;
    if (eff < minEff) {
        char buf[160];
        std::snprintf(buf, sizeof(buf),
                      "H1 相位覆盖效率不足（%.3f < %.3f；2P×15P 覆盖在窄带上会成倍浪费），回退旧 H1",
                      eff, minEff);
        return fail(buf);
    }
    constexpr int g = 15;
    const int64_t spanX = static_cast<int64_t>(axMax) - axMin + 1;
    const int64_t spanZ = static_cast<int64_t>(azMax) - azMin + 1;
    const int tilesX = static_cast<int>((spanX + kH1PStride - 1) / kH1PStride);
    const int tilesZ = static_cast<int>((spanZ + kH1PStride - 1) / kH1PStride);
    const int blocksX = (tilesX + 1023) / 1024;
    const int blocksZ = (tilesZ + 7679) / 7680;
    out.neededTiles = static_cast<long long>(tilesX) * tilesZ;
    // int32 坐标上界：填充分块内最大 x/y 坐标（tile 原点 + kP + bitmap 末列/行）。
    const int64_t maxFillX = static_cast<int64_t>(axMin) + static_cast<int64_t>(blocksX) * 2 * kH1P + 271;
    const int64_t maxFillZ = static_cast<int64_t>(azMin) + static_cast<int64_t>(blocksZ) * 15 * kH1P + 269;
    // rare 预计算范围：锚点区域 + 右侧/下侧 14 halo（bitmap 更大范围只影响不发射的锚点）。
    if (static_cast<int64_t>(axMin) < kI32Min || static_cast<int64_t>(azMin) < kI32Min ||
        static_cast<int64_t>(axMax) + 14 > kI32Max || static_cast<int64_t>(azMax) + 14 > kI32Max ||
        maxFillX > kI32Max || maxFillZ > kI32Max) {
        return fail("H1 相位坐标超出 int32 或几何不受支持");
    }
    // 与 scanWindowCounts 相同的距离分桶（w/h 为区块尺寸）。
    const int wide = axMax - axMin + g;
    const int high = azMax - azMin + g;
    const int64_t span2X = 2LL * wide, span2Z = 2LL * high;
    const int64_t maxD2 = span2X * span2X + span2Z * span2Z;
    int bucketShift = 0;
    while ((maxD2 >> bucketShift) > 1023 && bucketShift < 40) ++bucketShift;
    out.bucketShift = bucketShift;

    const int batchCap = h1PhaseBatchGroupsCap();
    const bool timing = h1PhaseTimingEnabled();
    const bool rareEnabled = !h1PhaseRareDisabled();
    const bool dbg = h1PhaseDispatchDbg() || std::getenv("SLIME_DEBUG") != nullptr;
    using Clock = std::chrono::steady_clock;
    const auto tEnter = Clock::now();

    // host rare 预计算：整个锚点区域一次（含 14 halo），不随小批重复。
    std::vector<RareHit> rareHits;
    double rareMs = 0.0;
    if (rareEnabled) {
        const auto tr0 = Clock::now();
        const auto hits = slime::findJavaRareHits(worldSeed, axMin, axMax + 14, azMin, azMax + 14);
        rareHits.reserve(hits.size());
        for (const auto& h : hits) rareHits.push_back(RareHit{ h.x, h.z });
        std::sort(rareHits.begin(), rareHits.end(), [](const RareHit& a, const RareHit& b) {
            if (a.x != b.x) return a.x < b.x;
            return a.z < b.z;
        });
        rareMs = std::chrono::duration<double, std::milli>(Clock::now() - tr0).count();
    }

    // 每块需要的 gi/gj 个数：x 块 remX>512 时两个 x 相位都要（512），否则只补 remX 个。
    std::vector<int> neededGi(static_cast<size_t>(blocksX)), neededGj(static_cast<size_t>(blocksZ));
    for (int bx = 0; bx < blocksX; ++bx) {
        const int64_t rem = static_cast<int64_t>(tilesX) - static_cast<int64_t>(bx) * 1024;
        neededGi[static_cast<size_t>(bx)] = static_cast<int>((rem < 512) ? rem : 512);
    }
    for (int bz = 0; bz < blocksZ; ++bz) {
        const int64_t rem = static_cast<int64_t>(tilesZ) - static_cast<int64_t>(bz) * 7680;
        neededGj[static_cast<size_t>(bz)] = static_cast<int>((rem < 512) ? rem : 512);
    }
    const auto batchShape = [&](int needGi, int needGj, int& bgx, int& bgz) {
        bgx = (std::min)(needGi, 16);
        bgz = (std::min)(needGj, (std::max)(1, batchCap / bgx));
    };
    int maxPack = 1;
    for (int bx = 0; bx < blocksX; ++bx) {
        for (int bz = 0; bz < blocksZ; ++bz) {
            int bgx = 0, bgz = 0;
            batchShape(neededGi[static_cast<size_t>(bx)], neededGj[static_cast<size_t>(bz)], bgx, bgz);
            maxPack = (std::max)(maxPack, bgx * bgz);
        }
    }
    const int planesPerGroup = 30;
    const char* packedFillEnv = std::getenv("SLIME_H1_PACKED_FILL");
    const bool packedFill = m_impl->kH1PhaseFill15C && m_impl->kH1PhaseStage15C &&
                            ((packedFillEnv == nullptr) || (std::atoi(packedFillEnv) != 0));
    const size_t bitmapBytes = static_cast<size_t>(maxPack) *
                               (packedFill ? 16u : 30u) * kH1PPlaneWords * sizeof(cl_uint);

    std::lock_guard<std::mutex> lock(m_impl->mu);
    cl_int rc = CL_SUCCESS;
    const auto releaseAll = [&](cl_mem a, cl_mem b, cl_mem c, cl_mem d, cl_mem e, cl_mem f) {
        for (cl_mem mm : { a, b, c, d, e, f }) {
            if (mm) m_impl->api.pfnReleaseMemObject(mm);
        }
    };
    const bool packTest = !packedFill && (std::getenv("SLIME_H1_PACK_TEST") != nullptr) &&
                          m_impl->kH1PhaseStage15C && m_impl->kH1PackCompact;
    cl_mem dBitmap = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_WRITE, bitmapBytes, nullptr, &rc);
    cl_mem dPacked = packTest
                         ? m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_WRITE,
                                                       static_cast<size_t>(maxPack) * 16u * kH1PPlaneWords *
                                                           sizeof(cl_uint), nullptr, &rc)
                         : nullptr;
    cl_mem dHits = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_WRITE_ONLY,
                                               static_cast<size_t>(maxHits) * sizeof(cl_int2), nullptr, &rc);
    cl_mem dCounts = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_WRITE_ONLY,
                                                 static_cast<size_t>(maxHits) * sizeof(cl_uchar), nullptr, &rc);
    cl_mem dCounter = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_WRITE, sizeof(cl_uint), nullptr, &rc);
    cl_mem dHist = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_WRITE, 1024 * sizeof(cl_uint), nullptr,
                                               &rc);
    size_t rareCap = 4096;
    cl_mem dRare = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_ONLY,
                                               rareCap * sizeof(H1PRareEntry), nullptr, &rc);
    if (!dBitmap || (packTest && !dPacked) || !dHits || !dCounts || !dCounter || !dHist || !dRare) {
        releaseAll(dBitmap, dHits, dCounts, dCounter, dHist, dRare);
        if (dPacked) m_impl->api.pfnReleaseMemObject(dPacked);
        return fail("H1 相位缓冲区创建失败");
    }
    const auto setArg = [&](cl_kernel k, cl_uint idx, size_t sz, const void* v) {
        return m_impl->api.pfnSetKernelArg(k, idx, sz, v) == CL_SUCCESS;
    };
    cl_kernel kFill = packedFill ? m_impl->kH1PhaseFill15C : m_impl->kH1PhaseFill15;
    cl_kernel kStage = (packedFill || packTest) ? m_impl->kH1PhaseStage15C : m_impl->kH1PhaseStage15;
    uint32_t zero = 0;
    m_impl->api.pfnEnqueueWriteBuffer(m_impl->queue, dCounter, CL_TRUE, 0, sizeof(zero), &zero, 0, nullptr,
                                      nullptr);
    {
        static const std::vector<cl_uint> zeros(1024, 0);
        m_impl->api.pfnEnqueueWriteBuffer(m_impl->queue, dHist, CL_TRUE, 0, 1024 * sizeof(cl_uint),
                                          zeros.data(), 0, nullptr, nullptr);
    }
    std::vector<H1PRareEntry> rareEntries;
    rareEntries.reserve(256);
    bool ok = true;
    bool cancelled = false;
    long long launchedGroups = 0;
    int batches = 0;
    for (int bx = 0; ok && !cancelled && bx < blocksX; ++bx) {
        const int needGi = neededGi[static_cast<size_t>(bx)];
        for (int bz = 0; ok && !cancelled && bz < blocksZ; ++bz) {
            const int needGj = neededGj[static_cast<size_t>(bz)];
            int bgx = 0, bgz = 0;
            batchShape(needGi, needGj, bgx, bgz);
            for (int gi0 = 0; ok && !cancelled && gi0 < needGi; gi0 += bgx) {
                const int curBgx = (std::min)(bgx, needGi - gi0);
                for (int gj0 = 0; ok && !cancelled && gj0 < needGj; gj0 += bgz) {
                    if (cancel.load(std::memory_order_relaxed)) {
                        cancelled = true;
                        break;
                    }
                    const int curBgz = (std::min)(bgz, needGj - gj0);
                    const int64_t baseX = static_cast<int64_t>(axMin) + static_cast<int64_t>(bx) * 2 * kH1P +
                                          static_cast<int64_t>(gi0) * kH1PStride;
                    const int64_t baseZ = static_cast<int64_t>(azMin) + static_cast<int64_t>(bz) * 15 * kH1P +
                                          static_cast<int64_t>(gj0) * kH1PStride;
                    const cl_int baseXi = static_cast<cl_int>(baseX);
                    const cl_int baseZi = static_cast<cl_int>(baseZ);
                    // 该小批 bitmap 覆盖的 rare 命中 → (group, plane, rowWords, bit) 表。
                    rareEntries.clear();
                    if (!rareHits.empty()) {
                        const int64_t xLo = baseX;
                        const int64_t xHi = baseX + kH1P + static_cast<int64_t>(curBgx - 1) * kH1PStride + 271;
                        const int64_t zLo = baseZ;
                        const int64_t zHi = baseZ + 14LL * kH1P +
                                            static_cast<int64_t>(curBgz - 1) * kH1PStride + 269;
                        auto it = std::lower_bound(rareHits.begin(), rareHits.end(), xLo,
                                                   [](const RareHit& a, int64_t v) { return a.x < v; });
                        for (; it != rareHits.end() && static_cast<int64_t>(it->x) <= xHi; ++it) {
                            if (it->z < zLo || it->z > zHi) continue;
                            const int64_t relX = static_cast<int64_t>(it->x) - axMin;
                            const int64_t relZ = static_cast<int64_t>(it->z) - azMin;
                            const int64_t cA = relX / kH1PStride;
                            const int64_t rA = relZ / kH1PStride;
                            const int64_t oxA = relX - cA * kH1PStride;
                            const int64_t ozA = relZ - rA * kH1PStride;
                            int64_t candC[2] = { cA, -1 };
                            int64_t candR[2] = { rA, -1 };
                            if (oxA <= 15) candC[1] = cA - 1;   // 落在左邻 tile 的右 halo
                            if (ozA <= 13) candR[1] = rA - 1;   // 落在上邻 tile 的下 halo
                            for (int ci = 0; ci < 2; ++ci) {
                                const int64_t c = candC[ci];
                                if (c < 0 || c >= tilesX) continue;
                                const int64_t cRel = c % 1024;
                                const int localK = static_cast<int>(cRel / 512);
                                const int giVal = static_cast<int>(cRel % 512);
                                if (c / 1024 != bx || giVal < gi0 || giVal >= gi0 + curBgx) continue;
                                const int64_t ox = relX - c * kH1PStride;
                                if (ox < 0 || ox >= kH1PBmw) continue;
                                for (int ri = 0; ri < 2; ++ri) {
                                    const int64_t r = candR[ri];
                                    if (r < 0 || r >= tilesZ) continue;
                                    const int64_t rRel = r % 7680;
                                    const int localB = static_cast<int>(rRel / 512);
                                    const int gjVal = static_cast<int>(rRel % 512);
                                    if (r / 7680 != bz || gjVal < gj0 || gjVal >= gj0 + curBgz) continue;
                                    const int64_t oz = relZ - r * kH1PStride;
                                    if (oz < 0 || oz >= kH1PBmh) continue;
                                    H1PRareEntry e;
                                    e.group = static_cast<cl_int>((gjVal - gj0) * curBgx + (giVal - gi0));
                                    e.plane = static_cast<cl_int>(localK * 15 + localB);
                                    e.rowWords = static_cast<cl_int>(oz * kH1PWords + (ox >> 5));
                                    e.mask = static_cast<cl_int>(uint32_t{ 1 } << (static_cast<unsigned>(ox) & 31u));
                                    rareEntries.push_back(e);
                                }
                            }
                        }
                    }
                    if (rareEntries.size() > rareCap) {
                        // 罕见：小批内 rare 命中过多，扩容后再写（不改变语义）。
                        m_impl->api.pfnReleaseMemObject(dRare);
                        rareCap = rareEntries.size() * 2;
                        dRare = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_ONLY,
                                                            rareCap * sizeof(H1PRareEntry), nullptr, &rc);
                        if (!dRare) {
                            ok = false;
                            break;
                        }
                    }
                    if (!rareEntries.empty()) {
                        if (m_impl->api.pfnEnqueueWriteBuffer(m_impl->queue, dRare, CL_TRUE, 0,
                                                              rareEntries.size() * sizeof(H1PRareEntry),
                                                              rareEntries.data(), 0, nullptr, nullptr) !=
                            CL_SUCCESS) {
                            ok = false;
                            break;
                        }
                    }
                    const cl_int groupsXi = static_cast<cl_int>(curBgx);
                    const cl_int groupsZi = static_cast<cl_int>(curBgz);
                    // ① fill
                    if (!setArg(kFill, 0, sizeof(worldSeed), &worldSeed) ||
                        !setArg(kFill, 1, sizeof(baseXi), &baseXi) ||
                        !setArg(kFill, 2, sizeof(baseZi), &baseZi) ||
                        !setArg(kFill, 3, sizeof(groupsXi), &groupsXi) ||
                        !setArg(kFill, 4, sizeof(groupsZi), &groupsZi) ||
                        !setArg(kFill, 5, sizeof(cl_mem), &dBitmap)) {
                        ok = false;
                        break;
                    }
                    if (packedFill) {
                        const cl_int rangeArgs[4] = { static_cast<cl_int>(axMin), static_cast<cl_int>(axMax),
                                                      static_cast<cl_int>(azMin), static_cast<cl_int>(azMax) };
                        if (!setArg(kFill, 6, sizeof(cl_int), &rangeArgs[0]) ||
                            !setArg(kFill, 7, sizeof(cl_int), &rangeArgs[1]) ||
                            !setArg(kFill, 8, sizeof(cl_int), &rangeArgs[2]) ||
                            !setArg(kFill, 9, sizeof(cl_int), &rangeArgs[3])) {
                            ok = false;
                            break;
                        }
                    }
                    const int64_t fillTasks = static_cast<int64_t>(curBgx) * curBgz *
                                              (kH1PBmh * kH1PWords);
                    const int fillLocalEnv = std::getenv("SLIME_H1_FILL_LOCAL")
                                                 ? std::atoi(std::getenv("SLIME_H1_FILL_LOCAL")) : 64;
                    const size_t fillLocal = (fillLocalEnv > 0 && fillLocalEnv <= 256)
                                                 ? static_cast<size_t>(fillLocalEnv) : 64;
                    const size_t fillGlobal = static_cast<size_t>(
                        ((fillTasks + static_cast<int64_t>(fillLocal) - 1) / static_cast<int64_t>(fillLocal)) *
                        static_cast<int64_t>(fillLocal));
                    if (m_impl->api.pfnEnqueueNDRangeKernel(m_impl->queue, kFill, 1, nullptr, &fillGlobal,
                                                            &fillLocal, 0, nullptr, nullptr) != CL_SUCCESS) {
                        ok = false;
                        break;
                    }
                    // ② 阶段 A/B（与旧 H1 相同的发射语义；rare 位在 LDS 内置入）
                    if (packTest) {
                        const cl_int groupsPack = static_cast<cl_int>(curBgx * curBgz);
                        const cl_int planeWordsPack = static_cast<cl_int>(kH1PPlaneWords);
                        const size_t packTotal = static_cast<size_t>(groupsPack) * static_cast<size_t>(planeWordsPack);
                        if (!setArg(m_impl->kH1PackCompact, 0, sizeof(cl_mem), &dBitmap) ||
                            !setArg(m_impl->kH1PackCompact, 1, sizeof(cl_mem), &dPacked) ||
                            !setArg(m_impl->kH1PackCompact, 2, sizeof(groupsPack), &groupsPack) ||
                            !setArg(m_impl->kH1PackCompact, 3, sizeof(planeWordsPack), &planeWordsPack) ||
                            m_impl->api.pfnEnqueueNDRangeKernel(m_impl->queue, m_impl->kH1PackCompact, 1, nullptr,
                                                                &packTotal, nullptr, 0, nullptr, nullptr) != CL_SUCCESS) {
                            ok = false;
                            break;
                        }
                    }
                    const cl_int rareCount = static_cast<cl_int>(rareEntries.size());
                    const int modeI = mode;
                    const int bucketShiftI = bucketShift;
                    const cl_long s2x = static_cast<cl_long>(start2x);
                    const cl_long s2z = static_cast<cl_long>(start2z);
                    const cl_long cut = static_cast<cl_long>(cutoffD2);
                    ok = setArg(kStage, 0, sizeof(baseXi), &baseXi) &&
                         setArg(kStage, 1, sizeof(baseZi), &baseZi) &&
                         setArg(kStage, 2, sizeof(groupsXi), &groupsXi) &&
                         setArg(kStage, 3, sizeof(thr), &thr) &&
                         setArg(kStage, 4, sizeof(axMin), &axMin) &&
                         setArg(kStage, 5, sizeof(axMax), &axMax) &&
                         setArg(kStage, 6, sizeof(azMin), &azMin) &&
                         setArg(kStage, 7, sizeof(azMax), &azMax) &&
                         setArg(kStage, 8, sizeof(maxHits), &maxHits) &&
                         setArg(kStage, 9, sizeof(cl_mem), packTest ? &dPacked : &dBitmap) &&
                         setArg(kStage, 10, sizeof(cl_mem), &dRare) &&
                         setArg(kStage, 11, sizeof(rareCount), &rareCount) &&
                         setArg(kStage, 12, sizeof(cl_mem), &dHits) &&
                         setArg(kStage, 13, sizeof(cl_mem), &dCounts) &&
                         setArg(kStage, 14, sizeof(cl_mem), &dCounter) &&
                         setArg(kStage, 15, sizeof(modeI), &modeI) &&
                         setArg(kStage, 16, sizeof(bucketShiftI), &bucketShiftI) &&
                         setArg(kStage, 17, sizeof(s2x), &s2x) &&
                         setArg(kStage, 18, sizeof(s2z), &s2z) &&
                         setArg(kStage, 19, sizeof(cut), &cut) &&
                         setArg(kStage, 20, sizeof(cl_mem), &dHist);
                    if (!ok) break;
                    const size_t stageGlobal = static_cast<size_t>(curBgx) * curBgz * 30u * 256u;
                    const size_t stageLocal = 256;
                    if (m_impl->api.pfnEnqueueNDRangeKernel(m_impl->queue, kStage, 1, nullptr, &stageGlobal,
                                                            &stageLocal, 0, nullptr, nullptr) != CL_SUCCESS) {
                        ok = false;
                        break;
                    }
                    launchedGroups += static_cast<long long>(curBgx) * curBgz;
                    ++batches;
                }
            }
        }
    }
    out.filledTiles = launchedGroups * 30;
    if (timing) {
        m_impl->api.pfnFinish(m_impl->queue);
    }
    if (!ok) {
        releaseAll(dBitmap, dHits, dCounts, dCounter, dHist, dRare);
        return fail("H1 相位内核派发失败");
    }
    if (timing) {
        const double ms = std::chrono::duration<double, std::milli>(Clock::now() - tEnter).count();
        const double fillMs = ms;   // 队列 in-order：包含 host 侧 rare 组装/参数设置
        std::fprintf(stderr,
                     "[h1-phase-dispatch] region=%d..%d x %d..%d eff=%.3f groups=%lld tiles=%lld "
                     "batches=%d rare=%zu(%.2f ms) total=%.2f ms  (%.1f M plane-chunk/s 含 stage)\n",
                     axMin, axMax, azMin, azMax, out.fillEfficiency,
                     static_cast<long long>(launchedGroups), static_cast<long long>(out.filledTiles), batches,
                     rareHits.size(), rareMs, ms,
                     fillMs > 0.0 ? static_cast<double>(out.filledTiles) *
                                            (kH1PBmw * kH1PBmh) / fillMs * 1e-6
                                  : 0.0);
    }
    // ③ 回读计数/直方图
    uint32_t total = 0;
    ok = m_impl->api.pfnEnqueueReadBuffer(m_impl->queue, dCounter, CL_TRUE, 0, sizeof(total), &total, 0,
                                          nullptr, nullptr) == CL_SUCCESS;
    if (ok && mode == 0) {
        ok = m_impl->api.pfnEnqueueReadBuffer(m_impl->queue, dHist, CL_TRUE, 0, sizeof(out.hist), out.hist, 0,
                                              nullptr, nullptr) == CL_SUCCESS;
    }
    const uint32_t n = ok ? (std::min)(total, maxHits) : 0u;
    if (ok && n > 0) {
        std::vector<cl_int2> pos(n);
        std::vector<unsigned char> cnts(n);
        const cl_int r1 = m_impl->api.pfnEnqueueReadBuffer(m_impl->queue, dHits, CL_FALSE, 0,
                                                           n * sizeof(cl_int2), pos.data(), 0, nullptr, nullptr);
        const cl_int r2 = m_impl->api.pfnEnqueueReadBuffer(m_impl->queue, dCounts, CL_FALSE, 0,
                                                           n * sizeof(cl_uchar), cnts.data(), 0, nullptr, nullptr);
        const cl_int r3 = m_impl->api.pfnFinish(m_impl->queue);
        ok = r1 == CL_SUCCESS && r2 == CL_SUCCESS && r3 == CL_SUCCESS;
        if (ok) {
            out.hits.resize(n);
            for (uint32_t i = 0; i < n; ++i) {
                out.hits[i].x = pos[i].s[0];
                out.hits[i].z = pos[i].s[1];
                out.hits[i].count = cnts[i];
            }
        }
    }
    releaseAll(dBitmap, dHits, dCounts, dCounter, dHist, dRare);
    if (!ok) return fail("H1 相位结果回读失败");
    out.total = total;
    out.truncated = total > maxHits;
    if (out.truncated) {
        m_lastError = "GPU hit cap exceeded; quality-truncated";
        if (err) *err = m_lastError;
    } else if (err) {
        err->clear();
    }
    (void)cancelled;
    if (dbg) {
        std::fprintf(stderr, "[h1-phase-dispatch] total=%u truncated=%d\n", out.total,
                     out.truncated ? 1 : 0);
    }
    return true;
}

bool GpuSession::patternStream(int64_t worldSeed, bool bedrock, int rows, int cols, int w, int h,
                               int axMin, int axMax, int azMin, int azMax, const uint32_t* enableMasks,
                               const uint32_t* greenMasks, uint32_t maxHits, const std::atomic<bool>& cancel,
                               std::vector<WindowCountHit>& out, std::string* err, bool* outTruncated,
                               uint32_t* outTotal)
{
    out.clear();
    if (!m_ready || !m_impl) {
        if (err) *err = "GPU 会话未就绪";
        return false;
    }
    if (!m_impl->kPatternStream) {
        if (err) *err = "图案流式内核不可用";
        return false;
    }
    if (rows < 1 || rows > 32 || cols < 1 || cols > 32 || w < cols || h < rows || !enableMasks ||
        !greenMasks) {
        if (err) *err = "图案流式参数非法";
        return false;
    }
    const int tileW = 256, tileH = 64;   // v3.10.12.5：与内核 PAT_TILE_H=64 对齐
    const int strideX = tileW - cols + 1, strideZ = tileH - rows + 1;
    const int tilesX = (w - cols + 1 + strideX - 1) / strideX;
    const int anchorRowsZ = h - rows + 1;
    const int totalTilesZ = (anchorRowsZ + strideZ - 1) / strideZ;
    const bool dbg = std::getenv("SLIME_DEBUG") != nullptr;
    const auto tEnter = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(m_impl->mu);
    const auto tLock = std::chrono::steady_clock::now();
    cl_kernel k = m_impl->kPatternStream;
    cl_int rc = CL_SUCCESS;
    cl_mem dHits = m_impl->api.pfnCreateBuffer(
        m_impl->ctx, CL_MEM_WRITE_ONLY,
        static_cast<size_t>(maxHits ? maxHits : 1) * sizeof(cl_int2), nullptr, &rc);
    cl_mem dCounter = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_WRITE, sizeof(cl_uint), nullptr, &rc);
    cl_mem dEn = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR,
                                             static_cast<size_t>(rows) * sizeof(cl_uint),
                                             const_cast<uint32_t*>(enableMasks), &rc);
    cl_mem dGr = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR,
                                             static_cast<size_t>(rows) * sizeof(cl_uint),
                                             const_cast<uint32_t*>(greenMasks), &rc);
    if (!dHits || !dCounter || !dEn || !dGr) {
        if (dHits) m_impl->api.pfnReleaseMemObject(dHits);
        if (dCounter) m_impl->api.pfnReleaseMemObject(dCounter);
        if (dEn) m_impl->api.pfnReleaseMemObject(dEn);
        if (dGr) m_impl->api.pfnReleaseMemObject(dGr);
        if (err) *err = "图案流式缓冲创建失败";
        return false;
    }
    const auto tAlloc = std::chrono::steady_clock::now();
    uint32_t zero = 0;
    m_impl->api.pfnEnqueueWriteBuffer(m_impl->queue, dCounter, CL_TRUE, 0, sizeof(zero), &zero, 0, nullptr,
                                      nullptr);
    const auto tZero = std::chrono::steady_clock::now();
    int bedrockFlag = bedrock ? 1 : 0;
    int ozBase = 0;
    const int minX = axMin, minZ = azMin;
    const auto setArg = [&](cl_uint idx, size_t sz, const void* v) {
        rc = m_impl->api.pfnSetKernelArg(k, idx, sz, v);
        return rc == CL_SUCCESS;
    };
    bool ok = setArg(0, sizeof(worldSeed), &worldSeed) && setArg(1, sizeof(bedrockFlag), &bedrockFlag) &&
              setArg(2, sizeof(minX), &minX) && setArg(3, sizeof(minZ), &minZ) && setArg(4, sizeof(w), &w) &&
              setArg(5, sizeof(h), &h) && setArg(6, sizeof(rows), &rows) && setArg(7, sizeof(cols), &cols) &&
              setArg(8, sizeof(ozBase), &ozBase) && setArg(9, sizeof(cl_mem), &dEn) &&
              setArg(10, sizeof(cl_mem), &dGr) && setArg(11, sizeof(axMin), &axMin) &&
              setArg(12, sizeof(axMax), &axMax) && setArg(13, sizeof(azMin), &azMin) &&
              setArg(14, sizeof(azMax), &azMax) && setArg(15, sizeof(maxHits), &maxHits) &&
              setArg(16, sizeof(cl_mem), &dHits) && setArg(17, sizeof(cl_mem), &dCounter);
    const auto tArgs = std::chrono::steady_clock::now();
    const int tilesPerBand = (std::max)(1, 1024 / strideZ);
    const size_t local = 256;
    size_t dispatches = 0;
    bool canceled = false;
    if (ok) {
        for (int startTileZ = 0; startTileZ < totalTilesZ; startTileZ += tilesPerBand) {
            if (cancel.load(std::memory_order_relaxed)) { canceled = true; break; }
            const int tilesZBand = (std::min)(tilesPerBand, totalTilesZ - startTileZ);
            ozBase = startTileZ * strideZ;
            if (m_impl->api.pfnSetKernelArg(k, 8, sizeof(ozBase), &ozBase) != CL_SUCCESS) {
                ok = false;
                break;
            }
            const size_t global = static_cast<size_t>(tilesX) * static_cast<size_t>(tilesZBand) * local;
            const cl_int err2 = m_impl->api.pfnEnqueueNDRangeKernel(m_impl->queue, k, 1, nullptr, &global, &local,
                                                                    0, nullptr, nullptr);
            if (err2 != CL_SUCCESS) {
                rc = err2;
                ok = false;
                break;
            }
            ++dispatches;
            // 每 4 个批次同步一次，使取消/关窗能在当前小批次后返回，而不是等全部 GPU 批次跑完。
            if ((dispatches % 4) == 0) {
                if (m_impl->api.pfnFinish(m_impl->queue) != CL_SUCCESS) { ok = false; break; }
                if (cancel.load(std::memory_order_relaxed)) { canceled = true; break; }
            }
        }
    }
    if (canceled) {
        m_impl->api.pfnFinish(m_impl->queue);
        m_impl->api.pfnReleaseMemObject(dHits);
        m_impl->api.pfnReleaseMemObject(dCounter);
        m_impl->api.pfnReleaseMemObject(dEn);
        m_impl->api.pfnReleaseMemObject(dGr);
        if (err) *err = "cancelled";
        return false;
    }
    const auto tDispatch = std::chrono::steady_clock::now();
    uint32_t total = 0;
    if (ok) {
        rc = m_impl->api.pfnEnqueueReadBuffer(m_impl->queue, dCounter, CL_TRUE, 0, sizeof(total), &total, 0, nullptr,
                                              nullptr);
        ok = (rc == CL_SUCCESS);
    }
    const auto tRead = std::chrono::steady_clock::now();
    if (!ok) {
        m_impl->api.pfnReleaseMemObject(dHits);
        m_impl->api.pfnReleaseMemObject(dCounter);
        m_impl->api.pfnReleaseMemObject(dEn);
        m_impl->api.pfnReleaseMemObject(dGr);
        if (err) *err = std::string("图案流式内核失败: ") + clErrorText(rc);
        return false;
    }
    if (outTotal) *outTotal = total;
    const uint32_t n = (maxHits == 0) ? 0u : (std::min)(total, maxHits);
    out.resize(n);
    if (n > 0) {
        std::vector<cl_int2> pos(n);
        const cl_int hitsRc = m_impl->api.pfnEnqueueReadBuffer(
            m_impl->queue, dHits, CL_TRUE, 0, n * sizeof(cl_int2), pos.data(), 0, nullptr, nullptr);
        if (hitsRc != CL_SUCCESS) {
            m_impl->api.pfnReleaseMemObject(dHits);
            m_impl->api.pfnReleaseMemObject(dCounter);
            m_impl->api.pfnReleaseMemObject(dEn);
            m_impl->api.pfnReleaseMemObject(dGr);
            if (err) *err = std::string("pattern hits read failed: ") + clErrorText(hitsRc);
            return false;
        }
        for (uint32_t i = 0; i < n; ++i) {
            out[i].x = pos[i].s[0];
            out[i].z = pos[i].s[1];
            out[i].count = 1;
        }
    }
    const auto tEnd = std::chrono::steady_clock::now();
    if (dbg) {
        const auto ms = [](auto a, auto b) {
            return std::chrono::duration<double, std::milli>(b - a).count();
        };
        std::fprintf(stderr,
                     "[gpu] 图案流式：入口→锁 %.2f | 分配 %.2f | 计数清零 %.2f | 设参 %.2f | 派发(%.0f 次) %.2f | "
                     "回读 %.2f | 总计 %.2f ms，命中 %u（上限 %u）\n",
                     ms(tEnter, tLock), ms(tLock, tAlloc), ms(tAlloc, tZero), ms(tZero, tArgs),
                     ms(tAlloc, tDispatch) > 0 ? 0.0 : 0.0, ms(tArgs, tDispatch), ms(tRead, tEnd),
                     ms(tEnter, tEnd), total, maxHits);
    }
    m_impl->api.pfnReleaseMemObject(dHits);
    m_impl->api.pfnReleaseMemObject(dCounter);
    m_impl->api.pfnReleaseMemObject(dEn);
    m_impl->api.pfnReleaseMemObject(dGr);
    if (maxHits != 0 && total > maxHits) {
        if (outTruncated) *outTruncated = true;
        if (err) *err = "GPU hit cap exceeded; quality-truncated";
    }
    return true;
}

bool GpuSession::scanWindowCounts(int64_t worldSeed, bool bedrock, int windowSize, int thr, int w, int h,
                                    int axMin, int axMax, int azMin, int azMax, uint32_t maxHits,
                                    int64_t startX, int64_t startZ, const std::atomic<bool>& cancel,
                                    std::vector<WindowCountHit>& out, std::string* err, uint32_t* outTotal,
                                    bool earlyStop, int64_t earlyStopTarget, uint32_t keepTop,
                                    bool* outTruncated)
{
    out.clear();
    if (!m_ready || !m_impl) {
        if (err) *err = "GPU 会话未就绪";
        return false;
    }
    if (!m_impl->kDensityStream) {
        if (err) *err = "流式密度匹配内核不可用";
        return false;
    }
    if (windowSize < 1 || windowSize > 15 || w <= 0 || h <= 0 || maxHits == 0) {
        if (err) *err = "流式匹配参数非法";
        return false;
    }

    // ================= v3.16.x：H1 生产路径的相位分派（默认关闭） =================
    //   `SLIME_RING_H1_PHASE=1` 且 Java/g=15/非 early-stop、2P×15P group 覆盖效率足够时，
    //   用相位内核（每批 bitmap 小分配）替代旧 density_stream_h1；语义保持：
    //   mode 0 全量命中（total 可 > maxHits）、start2x/start2z 距离口径、keepTop
    //   (d2,rank) 取最近、outTruncated、错误串。任何不满足 → 回退旧路径（默认行为不变）。
    if (!earlyStop && !bedrock && windowSize == 15 && m_impl && m_impl->kH1PhaseFill15 &&
        m_impl->kH1PhaseStage15 && h1PhaseProductionEnabled()) {
        const double phaseEff = h1PhaseCoverageEfficiencyImpl(axMin, axMax, azMin, azMax);
        const double phaseMinEff = h1PhaseMinEffImpl();
        const bool phaseEligible = phaseEff >= phaseMinEff;
        logH1PhaseOnce(phaseEligible,
                       phaseEligible ? nullptr : "2P×15P 覆盖效率不足（窄带/小区域会成倍浪费）");
        if (phaseEligible) {
            const int64_t st2x = 2LL * axMin - 2LL * startX + (windowSize - 1);
            const int64_t st2z = 2LL * azMin - 2LL * startZ + (windowSize - 1);
            H1PhaseScanResult ph;
            std::string phaseErr;
            if (h1PhaseScanCounts(worldSeed, axMin, axMax, azMin, azMax, thr, maxHits, 0, st2x, st2z, 0,
                                  cancel, ph, &phaseErr)) {
                if (outTotal) *outTotal = ph.total;
                if (ph.truncated) {
                    if (outTruncated) *outTruncated = true;
                    if (err) *err = phaseErr;
                }
                const uint32_t hitCount = static_cast<uint32_t>(ph.hits.size());
                uint32_t keep = hitCount;
                if (keepTop != 0 && keepTop < hitCount) keep = keepTop;
                out.clear();
                if (keep == hitCount) {
                    out = std::move(ph.hits);
                } else {
                    // 与旧路径相同的 (d2, rank) 口径取最近 keepTop 个。
                    const int64_t nAz = static_cast<int64_t>(azMax) - azMin + 1;
                    std::vector<std::pair<int64_t, std::pair<int64_t, uint32_t>>> order;
                    order.reserve(hitCount);
                    for (uint32_t i = 0; i < hitCount; ++i) {
                        const int hx = ph.hits[i].x, hz = ph.hits[i].z;
                        const int64_t off2x = 2LL * hx + (windowSize - 1) - 2 * startX;
                        const int64_t off2z = 2LL * hz + (windowSize - 1) - 2 * startZ;
                        const int64_t d2 = off2x * off2x + off2z * off2z;
                        const int64_t rank = (static_cast<int64_t>(hx) - axMin) * nAz +
                                             (static_cast<int64_t>(hz) - azMin);
                        order.emplace_back(d2, std::pair<int64_t, uint32_t>{ rank, i });
                    }
                    std::partial_sort(order.begin(), order.begin() + keep, order.end());
                    out.resize(keep);
                    for (uint32_t i = 0; i < keep; ++i) {
                        const auto& src = ph.hits[order[i].second.second];
                        out[i].x = src.x;
                        out[i].z = src.z;
                        out[i].count = src.count;
                    }
                }
                if (std::getenv("SLIME_DEBUG")) {
                    std::fprintf(stderr,
                                 "[gpu] 相位分派：%dx%d g=%d 阈值 %d，命中 %u（上限 %u，keepTop=%u，"
                                 "覆盖效率 %.3f）\n",
                                 w, h, windowSize, thr, ph.total, maxHits, keepTop, ph.fillEfficiency);
                }
                return true;
            }
            // 相位路径不可用/派发失败：回退旧 H1（不改变结果语义）。
            logH1PhaseOnce(false, phaseErr.c_str());
        }
    }


    // ================= v3.10.11.1：结果自优化（提前停止） =================
    // 用户开关开启时：按「到起点的最小可能距离」排序行带，逐带派发；
    // 每带回传后并入 TopN（(d2, rank) 与 CPU 完全同口径），
    // 一旦凑够 earlyStopTarget 且下一条带的最小可能 d2 > 当前第 N 名 d2（严格 >）即停止。
    // 未扫描区域的最小距离都大于当前阈值 ⇒ 不会漏掉任何更近的候选，结果与全量扫描逐条一致。
    bool useEarlyStop = earlyStop && earlyStopTarget > 0;
    if (useEarlyStop) {
        // 探针：先只扫最近的一带，估算命中密度；若太少（稀疏命中/低阈值之外）就退回旧路径，
        //   避免「每批同步」在需要全图扫描时反而变慢。
        const int gp_g = windowSize;
        const int gp_strideX = 256 - gp_g + 1, gp_strideZ = 256 - gp_g + 1;
        const int gp_tilesX = (w - gp_g + 1 + gp_strideX - 1) / gp_strideX;
        const int gp_anchorRowsZ = h - gp_g + 1;
        const int gp_totalTilesZ = (gp_anchorRowsZ + gp_strideZ - 1) / gp_strideZ;
        const int gp_bandTiles = (std::max)(1, 160 / gp_strideZ);
        int gp_bestStart = 0;
        int64_t gp_bestMin = -1;
        for (int gs = 0; gs < gp_totalTilesZ; gs += gp_bandTiles) {
            const int64_t azBase = static_cast<int64_t>(azMin) + static_cast<int64_t>(gs) * gp_strideZ;
            const int rows = (std::min)(gp_bandTiles, gp_totalTilesZ - gs);
            const int64_t azHi = (std::min)(azBase + static_cast<int64_t>(rows) * gp_strideZ - 1,
                                            static_cast<int64_t>(azMax));
            int64_t dz = 0;
            if (azHi >= azBase) {
                const int64_t lo = 2 * azBase + (gp_g - 1) - 2 * startZ;
                const int64_t hi = 2 * azHi + (gp_g - 1) - 2 * startZ;
                dz = (lo <= 0 && hi >= 0) ? 0 : (std::min)(std::llabs(lo), std::llabs(hi));
            }
            const int64_t xlo = 2 * static_cast<int64_t>(axMin) + (gp_g - 1) - 2 * startX;
            const int64_t xhi = 2 * static_cast<int64_t>(axMax) + (gp_g - 1) - 2 * startX;
            const int64_t dx = (xlo <= 0 && xhi >= 0) ? 0 : (std::min)(std::llabs(xlo), std::llabs(xhi));
            const int64_t md = dx * dx + dz * dz;
            if (gp_bestMin < 0 || md < gp_bestMin) {
                gp_bestMin = md;
                gp_bestStart = gs;
            }
        }
        const uint32_t gpHitCap = 64;
        cl_int gprc = CL_SUCCESS;
        cl_mem gpHits = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_WRITE_ONLY,
                                                    gpHitCap * sizeof(cl_int2), nullptr, &gprc);
        cl_mem gpCounts = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_WRITE_ONLY, gpHitCap * sizeof(cl_uchar),
                                                      nullptr, &gprc);
        cl_mem gpCounter = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_WRITE, sizeof(cl_uint), nullptr,
                                                       &gprc);
        if (gpHits && gpCounts && gpCounter) {
            std::lock_guard<std::mutex> gplock(m_impl->mu);
            cl_kernel gpk = m_impl->kDensityStream;
            const int minXg = axMin, minZg = azMin, gpg = gp_g;
            int gpmode = 0, gpoz = 0, gpbucket = 0;
            const int gpbedrock = bedrock ? 1 : 0;
            cl_long gpstart2x = 0, gpstart2z = 0, gpcut = 0;
            cl_mem gphist = nullptr;
            const auto setArgG = [&](cl_uint idx, size_t sz, const void* v) {
                return m_impl->api.pfnSetKernelArg(gpk, idx, sz, v) == CL_SUCCESS;
            };
            bool gpok = setArgG(0, sizeof(worldSeed), &worldSeed) && setArgG(1, sizeof(minXg), &minXg) &&
                        setArgG(2, sizeof(minZg), &minZg) && setArgG(3, sizeof(w), &w) &&
                        setArgG(4, sizeof(h), &h) && setArgG(5, sizeof(gpoz), &gpoz) &&
                        setArgG(6, sizeof(gpg), &gpg) && setArgG(7, sizeof(thr), &thr) &&
                        setArgG(8, sizeof(axMin), &axMin) && setArgG(9, sizeof(axMax), &axMax) &&
                        setArgG(10, sizeof(azMin), &azMin) && setArgG(11, sizeof(azMax), &azMax) &&
                        setArgG(12, sizeof(gpbedrock), &gpbedrock) && setArgG(13, sizeof(gpHitCap), &gpHitCap) &&
                        setArgG(14, sizeof(cl_mem), &gpHits) && setArgG(15, sizeof(cl_mem), &gpCounts) &&
                        setArgG(16, sizeof(cl_mem), &gpCounter) && setArgG(17, sizeof(gpmode), &gpmode) &&
                        setArgG(18, sizeof(gpbucket), &gpbucket) && setArgG(19, sizeof(gpstart2x), &gpstart2x) &&
                        setArgG(20, sizeof(gpstart2z), &gpstart2z) && setArgG(21, sizeof(gpcut), &gpcut) &&
                        setArgG(22, sizeof(cl_mem), &gphist);
            if (gpok) {
                const int rows = (std::min)(gp_bandTiles, gp_totalTilesZ - gp_bestStart);
                gpoz = gp_bestStart * gp_strideZ;
                m_impl->api.pfnSetKernelArg(gpk, 5, sizeof(gpoz), &gpoz);
                const uint32_t zeroG = 0;
                m_impl->api.pfnEnqueueWriteBuffer(m_impl->queue, gpCounter, CL_TRUE, 0, sizeof(zeroG), &zeroG, 0,
                                                  nullptr, nullptr);
                const size_t localG = 256;
                const size_t globalG = static_cast<size_t>(gp_tilesX) * static_cast<size_t>(rows) * localG;
                if (m_impl->api.pfnEnqueueNDRangeKernel(m_impl->queue, gpk, 1, nullptr, &globalG, &localG, 0,
                                                        nullptr, nullptr) != CL_SUCCESS) {
                    gpok = false;
                }
                if (gpok) {
                    uint32_t totalG = 0;
                    m_impl->api.pfnEnqueueReadBuffer(m_impl->queue, gpCounter, CL_TRUE, 0, sizeof(totalG), &totalG, 0,
                                                     nullptr, nullptr);
                    const int64_t need = (std::max)(int64_t{ 4 }, earlyStopTarget / 4);
                    if (static_cast<int64_t>(totalG) < need) useEarlyStop = false;
                }
            }
            m_impl->api.pfnReleaseMemObject(gpHits);
            m_impl->api.pfnReleaseMemObject(gpCounts);
            m_impl->api.pfnReleaseMemObject(gpCounter);
        } else {
            if (gpHits) m_impl->api.pfnReleaseMemObject(gpHits);
            if (gpCounts) m_impl->api.pfnReleaseMemObject(gpCounts);
            if (gpCounter) m_impl->api.pfnReleaseMemObject(gpCounter);
            useEarlyStop = false;
        }
    }
    if (useEarlyStop) {
        // H1 只作用于下面的通用密度路径（提前停止路径的批次几何按 stride=242 写死）。
        if (ringH1Requested()) logH1Once(false, "early-stop 路径不启用 H1");
        const int g2 = windowSize;
        const int tileW2 = 256, tileH2 = 256;
        const int strideX2 = tileW2 - g2 + 1, strideZ2 = tileH2 - g2 + 1;
        const int tilesX2 = (w - g2 + 1 + strideX2 - 1) / strideX2;
        const int anchorRowsZ2 = h - g2 + 1;
        const int totalTilesZ2 = (anchorRowsZ2 + strideZ2 - 1) / strideZ2;
        const int tilesPerBand2 = (std::max)(1, 160 / strideZ2);   // v3.10.11.1：细批次，近处少扫
        const size_t local2 = 256;
        const int64_t targetN = (std::min<int64_t>)(earlyStopTarget, static_cast<int64_t>(maxHits));

        struct Batch {
            int startTileZ = 0;
            int rows = 0;
            int64_t minD2 = 0;
        };
        const auto batchMinD2 = [&](int ozBaseRow, int rows) -> int64_t {
            // 内核里 oz 是「相对区域起点 minZ(=azMin) 的偏移」：绝对锚点行 = azMin + ozBaseRow + 行内偏移
            const int64_t azBase = static_cast<int64_t>(azMin) + static_cast<int64_t>(ozBaseRow);
            const int64_t azLo = (std::max)(azBase, static_cast<int64_t>(azMin));
            const int64_t azHi = (std::min)(azBase + static_cast<int64_t>(rows) * strideZ2 - 1,
                                            static_cast<int64_t>(azMax));
            int64_t dz = 0;
            if (azHi >= azLo) {
                const int64_t lo = 2 * azLo + (g2 - 1) - 2 * startZ;
                const int64_t hi = 2 * azHi + (g2 - 1) - 2 * startZ;
                dz = (lo <= 0 && hi >= 0) ? 0 : (std::min)(std::llabs(lo), std::llabs(hi));
            }
            const int64_t xlo = 2 * static_cast<int64_t>(axMin) + (g2 - 1) - 2 * startX;
            const int64_t xhi = 2 * static_cast<int64_t>(axMax) + (g2 - 1) - 2 * startX;
            const int64_t dx = (xlo <= 0 && xhi >= 0) ? 0 : (std::min)(std::llabs(xlo), std::llabs(xhi));
            return dx * dx + dz * dz;
        };
        std::vector<Batch> batches;
        batches.reserve(static_cast<size_t>(totalTilesZ2 / tilesPerBand2 + 1));
        for (int s = 0; s < totalTilesZ2; s += tilesPerBand2) {
            Batch b;
            b.startTileZ = s;
            b.rows = (std::min)(tilesPerBand2, totalTilesZ2 - s);
            b.minD2 = batchMinD2(s * strideZ2, b.rows);
            batches.push_back(b);
        }
        std::sort(batches.begin(), batches.end(), [](const Batch& a, const Batch& b) {
            if (a.minD2 != b.minD2) return a.minD2 < b.minD2;
            return a.startTileZ < b.startTileZ;
        });

        struct Cand {
            int64_t d2 = 0;
            int64_t rank = 0;
            int x = 0;
            int z = 0;
            int count = 0;
        };
        const auto betterCand = [](const Cand& a, const Cand& b) {
            if (a.d2 != b.d2) return a.d2 < b.d2;
            return a.rank < b.rank;
        };
        std::priority_queue<Cand, std::vector<Cand>, decltype(betterCand)> heap(betterCand);
        const int64_t nAz2 = static_cast<int64_t>(azMax) - azMin + 1;

        std::lock_guard<std::mutex> lock2(m_impl->mu);
        cl_kernel k2 = m_impl->kDensityStream;
        cl_int rc2 = CL_SUCCESS;
        cl_mem dHits2 = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_WRITE_ONLY,
                                                    static_cast<size_t>(maxHits) * sizeof(cl_int2), nullptr, &rc2);
        cl_mem dCounts2 = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_WRITE_ONLY,
                                                      static_cast<size_t>(maxHits) * sizeof(cl_uchar), nullptr, &rc2);
        cl_mem dCounter2 = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_WRITE, sizeof(cl_uint), nullptr, &rc2);
        if (!dHits2 || !dCounts2 || !dCounter2) {
            if (dHits2) m_impl->api.pfnReleaseMemObject(dHits2);
            if (dCounts2) m_impl->api.pfnReleaseMemObject(dCounts2);
            if (dCounter2) m_impl->api.pfnReleaseMemObject(dCounter2);
            if (err) *err = "结果自优化缓冲区创建失败";
            return false;
        }
        const int minX2 = axMin, minZ2 = azMin;
        int mode2 = 0, ozBase2 = 0, bucketShift2 = 0;
        const int bedrockFlag2 = bedrock ? 1 : 0;
        cl_long start2x2 = 0, start2z2 = 0, cutoff2 = 0;
        cl_mem hist2 = nullptr;
        const auto setArg2 = [&](cl_uint idx, size_t sz, const void* v) {
            rc2 = m_impl->api.pfnSetKernelArg(k2, idx, sz, v);
            return rc2 == CL_SUCCESS;
        };
        bool ok2 = setArg2(0, sizeof(worldSeed), &worldSeed) && setArg2(1, sizeof(minX2), &minX2) &&
                   setArg2(2, sizeof(minZ2), &minZ2) && setArg2(3, sizeof(w), &w) && setArg2(4, sizeof(h), &h) &&
                   setArg2(5, sizeof(ozBase2), &ozBase2) && setArg2(6, sizeof(g2), &g2) &&
                   setArg2(7, sizeof(thr), &thr) && setArg2(8, sizeof(axMin), &axMin) &&
                   setArg2(9, sizeof(axMax), &axMax) && setArg2(10, sizeof(azMin), &azMin) &&
                   setArg2(11, sizeof(azMax), &azMax) && setArg2(12, sizeof(bedrockFlag2), &bedrockFlag2) &&
                   setArg2(13, sizeof(maxHits), &maxHits) && setArg2(14, sizeof(cl_mem), &dHits2) &&
                   setArg2(15, sizeof(cl_mem), &dCounts2) && setArg2(16, sizeof(cl_mem), &dCounter2) &&
                   setArg2(17, sizeof(mode2), &mode2) && setArg2(18, sizeof(bucketShift2), &bucketShift2) &&
                   setArg2(19, sizeof(start2x2), &start2x2) && setArg2(20, sizeof(start2z2), &start2z2) &&
                   setArg2(21, sizeof(cutoff2), &cutoff2) && setArg2(22, sizeof(cl_mem), &hist2);

        uint32_t zero2 = 0;
        bool finished = false;
        size_t processed2 = 0;
        for (size_t bi = 0; ok2 && bi < batches.size() && !finished; ++bi) {
            if (cancel.load(std::memory_order_relaxed)) break;
            const Batch& b = batches[bi];
            // 计数清零用异步写（队列有序：写 → 内核读，无需等待），省掉每批一次阻塞往返
            m_impl->api.pfnEnqueueWriteBuffer(m_impl->queue, dCounter2, CL_FALSE, 0, sizeof(zero2), &zero2, 0,
                                              nullptr, nullptr);
            ozBase2 = b.startTileZ * strideZ2;
            if (m_impl->api.pfnSetKernelArg(k2, 5, sizeof(ozBase2), &ozBase2) != CL_SUCCESS) {
                ok2 = false;
                break;
            }
            const size_t global2 = static_cast<size_t>(tilesX2) * static_cast<size_t>(b.rows) * local2;
            if (m_impl->api.pfnEnqueueNDRangeKernel(m_impl->queue, k2, 1, nullptr, &global2, &local2, 0, nullptr,
                                                    nullptr) != CL_SUCCESS) {
                ok2 = false;
                break;
            }
            uint32_t total2 = 0;
            m_impl->api.pfnEnqueueReadBuffer(m_impl->queue, dCounter2, CL_TRUE, 0, sizeof(total2), &total2, 0,
                                              nullptr, nullptr);
            ++processed2;
            if (std::getenv("SLIME_DEBUG")) {
                std::fprintf(stderr, "[gpu] batch bi=%zu minD2=%lld total=%u\n", bi,
                             static_cast<long long>(b.minD2), total2);
            }
            if (total2 > maxHits) {
                ok2 = false;
                break;
            }
            if (total2 > 0) {
                std::vector<cl_int2> pos2(total2);
                std::vector<unsigned char> cnts2(total2);
                m_impl->api.pfnEnqueueReadBuffer(m_impl->queue, dHits2, CL_TRUE, 0, total2 * sizeof(cl_int2),
                                                 pos2.data(), 0, nullptr, nullptr);
                m_impl->api.pfnEnqueueReadBuffer(m_impl->queue, dCounts2, CL_TRUE, 0, total2 * sizeof(cl_uchar),
                                                 cnts2.data(), 0, nullptr, nullptr);
                for (uint32_t i = 0; i < total2; ++i) {
                    const int hx = pos2[i].s[0], hz = pos2[i].s[1];
                    const int64_t off2x = 2 * static_cast<int64_t>(hx) + (g2 - 1) - 2 * startX;
                    const int64_t off2z = 2 * static_cast<int64_t>(hz) + (g2 - 1) - 2 * startZ;
                    Cand c;
                    c.d2 = off2x * off2x + off2z * off2z;
                    c.rank = (static_cast<int64_t>(hx) - axMin) * nAz2 + (static_cast<int64_t>(hz) - azMin);
                    c.x = hx;
                    c.z = hz;
                    c.count = cnts2[i];
                    if (static_cast<int64_t>(heap.size()) < targetN) {
                        heap.push(c);
                    } else if (betterCand(c, heap.top())) {
                        heap.pop();
                        heap.push(c);
                    }
                }
            }
            if (static_cast<int64_t>(heap.size()) >= targetN) {
                const int64_t worstD2 = heap.top().d2;
                if (bi + 1 >= batches.size() || batches[bi + 1].minD2 > worstD2) finished = true;
            }
        }
        // 命中超过单带上限：回退 CPU（与旧行为一致，保证语义）
        if (ok2 && !finished && cancel.load(std::memory_order_relaxed)) {
            m_impl->api.pfnReleaseMemObject(dHits2);
            m_impl->api.pfnReleaseMemObject(dCounts2);
            m_impl->api.pfnReleaseMemObject(dCounter2);
            return false;
        }
        if (!ok2) {
            m_impl->api.pfnReleaseMemObject(dHits2);
            m_impl->api.pfnReleaseMemObject(dCounts2);
            m_impl->api.pfnReleaseMemObject(dCounter2);
            if (err) *err = "结果自优化内核失败或单带命中超过上限";
            return false;
        }
        m_impl->api.pfnReleaseMemObject(dHits2);
        m_impl->api.pfnReleaseMemObject(dCounts2);
        m_impl->api.pfnReleaseMemObject(dCounter2);
        out.clear();
        if (outTotal) *outTotal = static_cast<uint32_t>(heap.size());
        out.reserve(heap.size());
        while (!heap.empty()) {
            const Cand& c = heap.top();
            WindowCountHit h2;
            h2.x = c.x;
            h2.z = c.z;
            h2.count = c.count;
            out.push_back(h2);
            heap.pop();
        }
        if (std::getenv("SLIME_DEBUG")) {
            std::fprintf(stderr, "[gpu] selfopt processed=%zu/%zu retained=%zu target=%lld\n", processed2,
                         batches.size(), out.size(), static_cast<long long>(targetN));
            std::fprintf(stderr, "[gpu] 结果自优化：%dx%d g=%d 阈值 %d，保留 %zu 个（目标 %lld，批次 %zu）\n", w, h, g2,
                         thr, out.size(), static_cast<long long>(targetN), batches.size());
        }
        return true;
    }

    const int g = windowSize;
    const int tileW = 256, tileH = 256;   // v3.15.x：与内核 DENS_TILE_H=256 对齐（减少垂直重叠哈希，实测约 -10%）
    // v3.14.0 H1：认证式两级预筛（默认启用；SLIME_RING_H1=0 回退基线；仅 g=15，仅此通用路径）。
    //   锚点按 4x4 分块 → tile 锚点步长固定 240（4 锚点/块 × 60 块），与内核 DENS_H1_STRIDE 对应；
    //   关闭时步长/内核与基线完全一致。
    const bool h1 = ringH1Requested() && g == 15 && m_impl->kDensityStreamH1 != nullptr;
    if (ringH1Requested()) {
        if (g == 15) {
            logH1Once(h1, h1 ? nullptr : "内核不可用");
        } else {
            logH1Once(false, "H1 仅支持 g=15");
        }
    }
    const int strideX = h1 ? kH1AnchorStride : tileW - g + 1;
    const int strideZ = h1 ? kH1AnchorStride : tileH - g + 1;
    if (w < g || h < g) {
        if (err) *err = "区域小于窗口";
        return false;
    }
    const int tilesX = (w - g + 1 + strideX - 1) / strideX;

    const auto tAllStart = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(m_impl->mu);
    cl_kernel k = h1 ? m_impl->kDensityStreamH1 : m_impl->kDensityStream;
    cl_int rc = CL_SUCCESS;
    cl_mem dHits = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_WRITE_ONLY,
                                               static_cast<size_t>(maxHits) * sizeof(cl_int2), nullptr, &rc);
    cl_mem dCounts = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_WRITE_ONLY,
                                                 static_cast<size_t>(maxHits) * sizeof(cl_uchar), nullptr, &rc);
    cl_mem dCounter = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_WRITE, sizeof(cl_uint), nullptr, &rc);
    cl_mem dHist = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_WRITE, 1024 * sizeof(cl_uint), nullptr,
                                               &rc);
    if (!dHits || !dCounts || !dCounter || !dHist) {
        if (dHits) m_impl->api.pfnReleaseMemObject(dHits);
        if (dCounts) m_impl->api.pfnReleaseMemObject(dCounts);
        if (dCounter) m_impl->api.pfnReleaseMemObject(dCounter);
        if (dHist) m_impl->api.pfnReleaseMemObject(dHist);
        if (err) *err = "流式匹配缓冲区创建失败";
        return false;
    }
    if (std::getenv("SLIME_DEBUG")) {
        std::fprintf(stderr, "[gpu] alloc %.2f ms\n",
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tAllStart)
                         .count());
    }
    const int minX = axMin;
    const int minZ = azMin;
    const int64_t spanX = 2LL * w, spanZ = 2LL * h;
    const int64_t maxD2 = spanX * spanX + spanZ * spanZ;
    int bucketShift = 0;
    while ((maxD2 >> bucketShift) > 1023 && bucketShift < 40) ++bucketShift;
    const int64_t start2x = 2 * static_cast<int64_t>(axMin) - 2 * startX + (g - 1);
    const int64_t start2z = 2 * static_cast<int64_t>(azMin) - 2 * startZ + (g - 1);

    const auto setArg = [&](cl_uint idx, size_t sz, const void* v) {
        rc = m_impl->api.pfnSetKernelArg(k, idx, sz, v);
        return rc == CL_SUCCESS;
    };
    int mode = 0, ozBase = 0;
    const int bedrockFlag = bedrock ? 1 : 0;
    cl_mem histNull = nullptr;   // v3.10.12.1：块预留路径不再需要直方图原子
    cl_long start2xCl = static_cast<cl_long>(start2x), start2zCl = static_cast<cl_long>(start2z), cutoffD2 = 0;
    bool ok = setArg(0, sizeof(worldSeed), &worldSeed) && setArg(1, sizeof(minX), &minX) &&
              setArg(2, sizeof(minZ), &minZ) && setArg(3, sizeof(w), &w) && setArg(4, sizeof(h), &h) &&
              setArg(5, sizeof(ozBase), &ozBase) && setArg(6, sizeof(g), &g) && setArg(7, sizeof(thr), &thr) &&
              setArg(8, sizeof(axMin), &axMin) && setArg(9, sizeof(axMax), &axMax) &&
              setArg(10, sizeof(azMin), &azMin) && setArg(11, sizeof(azMax), &azMax) &&
              setArg(12, sizeof(bedrockFlag), &bedrockFlag) && setArg(13, sizeof(maxHits), &maxHits) &&
              setArg(14, sizeof(cl_mem), &dHits) && setArg(15, sizeof(cl_mem), &dCounts) &&
              setArg(16, sizeof(cl_mem), &dCounter) && setArg(17, sizeof(mode), &mode) &&
              setArg(18, sizeof(bucketShift), &bucketShift) && setArg(19, sizeof(start2xCl), &start2xCl) &&
              setArg(20, sizeof(start2zCl), &start2zCl) && setArg(21, sizeof(cutoffD2), &cutoffD2) &&
              setArg(22, sizeof(cl_mem), &histNull);

    const int anchorRowsZ = h - g + 1;
    const int totalTilesZ = (anchorRowsZ + strideZ - 1) / strideZ;
    const int tilesPerBand = (std::max)(1, 1024 / strideZ);
    const size_t local = 256;

    uint32_t zero = 0;
    const auto runPass = [&](int passMode, int64_t passCutoff) -> bool {
        cl_long cut = static_cast<cl_long>(passCutoff);
        if (m_impl->api.pfnSetKernelArg(k, 17, sizeof(passMode), &passMode) != CL_SUCCESS) return false;
        if (m_impl->api.pfnSetKernelArg(k, 21, sizeof(cut), &cut) != CL_SUCCESS) return false;
        m_impl->api.pfnEnqueueWriteBuffer(m_impl->queue, dCounter, CL_TRUE, 0, sizeof(zero), &zero, 0, nullptr,
                                          nullptr);
        for (int startTileZ = 0; startTileZ < totalTilesZ; startTileZ += tilesPerBand) {
            if (cancel.load(std::memory_order_relaxed)) return true;
            const int tilesZBand = (std::min)(tilesPerBand, totalTilesZ - startTileZ);
            ozBase = startTileZ * strideZ;
            if (m_impl->api.pfnSetKernelArg(k, 5, sizeof(ozBase), &ozBase) != CL_SUCCESS) return false;
            const size_t global = static_cast<size_t>(tilesX) * static_cast<size_t>(tilesZBand) * local;
            const cl_int err2 = m_impl->api.pfnEnqueueNDRangeKernel(m_impl->queue, k, 1, nullptr, &global, &local,
                                                                    0, nullptr, nullptr);
            if (err2 != CL_SUCCESS) {
                rc = err2;
                return false;
            }
        }
        return true;
    };

    uint32_t total = 0;
    const auto tDbg0 = std::chrono::steady_clock::now();
    if (ok) {
        ok = runPass(0, 0);
        if (ok) {
            uint32_t hist[1024] = { 0 };
            const double tDispatchMs =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tDbg0).count();
            if (std::getenv("SLIME_DEBUG")) {
                std::fprintf(stderr, "[gpu] dispatch+kernel %.2f ms (%dx%d)\n", tDispatchMs, w, h);
            }
            rc = m_impl->api.pfnEnqueueReadBuffer(m_impl->queue, dCounter, CL_TRUE, 0, sizeof(total), &total, 0,
                                                  nullptr, nullptr);
            if (rc != CL_SUCCESS) {
                ok = false;
            }
            const double tCounterMs =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tDbg0).count();
            if (std::getenv("SLIME_DEBUG")) {
                std::fprintf(stderr, "[gpu] counter read %.2f ms (%dx%d total=%u)\n", tCounterMs, w, h, total);
            }
            rc = m_impl->api.pfnEnqueueReadBuffer(m_impl->queue, dHist, CL_TRUE, 0, sizeof(hist), hist, 0, nullptr,
                                                  nullptr);
            if (rc != CL_SUCCESS) ok = false;
            // v3.9.8（正确性优先）：暂不启用回读裁剪 —— 实测裁剪后与 CPU 结果偶有不一致；
            //   先保证「命中 < 上限时全部回传」，密集超限仍回退 CPU。
            const uint32_t keepTarget = 0xFFFFFFFFu;
            if (total > keepTarget && total <= maxHits * 4u) {
                uint32_t acc = 0;
                int cutBucket = -1;
                for (int b = 0; b < 1024; ++b) {
                    acc += hist[b];
                    if (acc >= keepTarget) {
                        cutBucket = b;
                        break;
                    }
                }
                if (cutBucket >= 0) {
                    const int64_t cutD2 = ((static_cast<int64_t>(cutBucket) + 1) << bucketShift) - 1;
                    ok = runPass(1, cutD2);
                    if (ok) {
                        rc = m_impl->api.pfnEnqueueReadBuffer(m_impl->queue, dCounter, CL_TRUE, 0, sizeof(total),
                                                              &total, 0, nullptr, nullptr);
                        if (rc != CL_SUCCESS) ok = false;
                    }
                }
            }
        }
    }
    if (!ok) {
        m_impl->api.pfnReleaseMemObject(dHits);
        m_impl->api.pfnReleaseMemObject(dCounts);
        m_impl->api.pfnReleaseMemObject(dCounter);
        m_impl->api.pfnReleaseMemObject(dHist);
        if (err) *err = std::string("流式匹配内核失败: ") + clErrorText(rc);
        return false;
    }
    if (std::getenv("SLIME_DEBUG")) {
        std::fprintf(stderr, "[gpu] 流式匹配：%dx%d g=%d 阈值 %d，命中 %u（上限 %u，分桶位移 %d）\n", w, h, g, thr,
                     total, maxHits, bucketShift);
    }
    if (outTotal) *outTotal = total;
    const uint32_t n = (std::min)(total, maxHits);
    if (n > 0) {
        std::vector<cl_int2> pos(n);
        std::vector<unsigned char> cnts(n);
        // v3.10.12.2：两个回读异步入队、只 Finish 一次（小到中等区域能省一次驱动往返）
        const cl_int hitsRc = m_impl->api.pfnEnqueueReadBuffer(
            m_impl->queue, dHits, CL_FALSE, 0, n * sizeof(cl_int2), pos.data(), 0, nullptr, nullptr);
        const cl_int cntsRc = m_impl->api.pfnEnqueueReadBuffer(
            m_impl->queue, dCounts, CL_FALSE, 0, n * sizeof(cl_uchar), cnts.data(), 0, nullptr, nullptr);
        const cl_int finishRc = m_impl->api.pfnFinish(m_impl->queue);
        if (hitsRc != CL_SUCCESS || cntsRc != CL_SUCCESS || finishRc != CL_SUCCESS) {
            m_impl->api.pfnReleaseMemObject(dHits);
            m_impl->api.pfnReleaseMemObject(dCounts);
            m_impl->api.pfnReleaseMemObject(dCounter);
            m_impl->api.pfnReleaseMemObject(dHist);
            if (err) *err = "density hits read failed";
            return false;
        }
        if (std::getenv("SLIME_DEBUG")) {
            const double tReadMs =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tDbg0).count();
            std::fprintf(stderr, "[gpu] hits read %.2f ms (%dx%d n=%u)\n", tReadMs, w, h, n);
        }
        // v3.10.12.1：先在会话内筛出最近的 keepTop 个（(d2,rank) 与引擎同口径）——
        //   命中可能上百万，逐条填给上层再截断是本路径最大的宿主开销。
        uint32_t keep = (keepTop == 0 || keepTop >= n) ? n : keepTop;
        out.resize(keep);
        if (keep < n) {
            // v3.10.12.2：先算全部 d2 并做 1024 桶直方图（顺序访问，避免 nth_element 的随机访问）；
            //   找到「第 keep 名」所在桶后，仅收集 ≤ 该桶上界的候选（通常 keep+一个桶的量），
            //   再按 (d2,rank) 精确取前 keep。15 万命中场景从 ~1.9 ms 降到 ~0.4 ms。
            std::vector<int64_t> d2s(n);
            const auto d2Of = [&](uint32_t i) -> int64_t {
                const int hx = pos[i].s[0], hz = pos[i].s[1];
                const int64_t off2x = 2 * static_cast<int64_t>(hx) + (g - 1) - 2 * startX;
                const int64_t off2z = 2 * static_cast<int64_t>(hz) + (g - 1) - 2 * startZ;
                return off2x * off2x + off2z * off2z;
            };
            int64_t maxOff2x = (std::max)(std::llabs(2 * static_cast<int64_t>(axMin) + (g - 1) - 2 * startX),
                                          std::llabs(2 * static_cast<int64_t>(axMax) + (g - 1) - 2 * startX));
            int64_t maxOff2z = (std::max)(std::llabs(2 * static_cast<int64_t>(azMin) + (g - 1) - 2 * startZ),
                                          std::llabs(2 * static_cast<int64_t>(azMax) + (g - 1) - 2 * startZ));
            int64_t maxD2 = maxOff2x * maxOff2x + maxOff2z * maxOff2z;
            int shift = 0;
            while ((maxD2 >> shift) >= 1024 && shift < 40) ++shift;
            const uint32_t kBins = 1024;
            std::vector<uint32_t> hist(kBins, 0);
            for (uint32_t i = 0; i < n; ++i) {
                d2s[i] = d2Of(i);
                uint32_t b = static_cast<uint32_t>(d2s[i] >> shift);
                if (b >= kBins) b = kBins - 1;
                ++hist[b];
            }
            uint32_t acc = 0;
            int cutBin = static_cast<int>(kBins) - 1;
            for (uint32_t b = 0; b < kBins; ++b) {
                acc += hist[b];
                if (acc >= static_cast<uint32_t>(keep)) {
                    cutBin = static_cast<int>(b);
                    break;
                }
            }
            const int64_t cutD2 = (static_cast<int64_t>(cutBin) + 1) * (static_cast<int64_t>(1) << shift) - 1;
            std::vector<uint32_t> cand;
            cand.reserve(static_cast<size_t>(keep) + 64);
            for (uint32_t i = 0; i < n; ++i) {
                if (d2s[i] <= cutD2) cand.push_back(i);
            }
            if (cand.size() > keep) {
                const int64_t nAz = static_cast<int64_t>(azMax) - azMin + 1;
                std::vector<std::pair<int64_t, std::pair<int64_t, uint32_t>>> order;
                order.reserve(cand.size());
                for (uint32_t idx : cand) {
                    const int hx = pos[idx].s[0], hz = pos[idx].s[1];
                    const int64_t rank =
                        (static_cast<int64_t>(hx) - axMin) * nAz + (static_cast<int64_t>(hz) - azMin);
                    order.emplace_back(d2s[idx], std::pair<int64_t, uint32_t>{ rank, idx });
                }
                std::sort(order.begin(), order.end());
                cand.resize(static_cast<size_t>(keep));
                for (uint32_t i = 0; i < keep; ++i) cand[i] = order[i].second.second;
            }
            for (uint32_t i = 0; i < keep; ++i) {
                out[i].x = pos[cand[i]].s[0];
                out[i].z = pos[cand[i]].s[1];
                out[i].count = cnts[cand[i]];
            }
        } else {
            for (uint32_t i = 0; i < n; ++i) {
                out[i].x = pos[i].s[0];
                out[i].z = pos[i].s[1];
                out[i].count = cnts[i];
            }
        }
    }
    const double tBeforeRel =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tAllStart).count();
    if (std::getenv("SLIME_DEBUG")) {
        std::fprintf(stderr, "[gpu] select/fill done %.2f ms (%dx%d)\n", tBeforeRel, w, h);
    }
    m_impl->api.pfnReleaseMemObject(dHits);
    m_impl->api.pfnReleaseMemObject(dCounts);
    m_impl->api.pfnReleaseMemObject(dCounter);
    m_impl->api.pfnReleaseMemObject(dHist);
    if (std::getenv("SLIME_DEBUG")) {
        std::fprintf(stderr, "[gpu] before-release %.2f ms (rel %.2f ms)\n", tBeforeRel,
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tAllStart)
                             .count() -
                         tBeforeRel);
        const double totalMs =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tAllStart).count();
        const double afterReadMs =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tAllStart).count();
        (void)afterReadMs;
        std::fprintf(stderr, "[gpu] matchDensity total %.2f ms (%dx%d n=%u)\n", totalMs, w, h, total);
    }
    if (total > maxHits) {
        if (outTruncated) *outTruncated = true;
        if (err) *err = "GPU hit cap exceeded; quality-truncated";
    }
    return true;
}


bool GpuSession::annulusCoverage(const int* pref2d, int w, int h, int originX, int originZ,
                                 int step, int nx, int nz, int firstX, int firstZ, int innerRadius,
                                 int outerRadius, std::vector<int>& out, std::string* err)
{
    if (!m_ready || !m_impl) {
        m_lastError = "GPU 会话未就绪";
        if (err) *err = m_lastError;
        return false;
    }
    if (!m_impl->kAnnulus) {
        m_lastError = "环形覆盖内核不可用";
        if (err) *err = m_lastError;
        return false;
    }
    if (!pref2d || w <= 0 || h <= 0 || nx <= 0 || nz <= 0) {
        m_lastError = "环形覆盖参数非法";
        if (err) *err = m_lastError;
        return false;
    }
    const size_t prefCount = static_cast<size_t>(w + 1) * static_cast<size_t>(h + 1);
    const size_t prefBytes = prefCount * sizeof(cl_int);
    const size_t outCount = static_cast<size_t>(nx) * static_cast<size_t>(nz);
    const size_t outBytes = outCount * sizeof(cl_int);

    std::lock_guard<std::mutex> lock(m_impl->mu);
    cl_kernel k = m_impl->kAnnulus;
    cl_int rc = CL_SUCCESS;

    // v3.7.7：前缀表缓冲常驻（容量不够才重建），之后只用 enqueueWriteBuffer 覆盖内容
    if (m_impl->prefCap < prefBytes) {
        if (m_impl->prefBuf) {
            m_impl->api.pfnReleaseMemObject(m_impl->prefBuf);
            m_impl->prefBuf = nullptr;
            m_impl->prefCap = 0;
        }
        m_impl->prefBuf = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_ONLY, prefBytes, nullptr, &rc);
        if (!m_impl->prefBuf || rc != CL_SUCCESS) {
            m_impl->prefBuf = nullptr;
            m_lastError = std::string("环形覆盖前缀表缓冲创建失败: ") + clErrorText(rc);
            if (err) *err = m_lastError;
            return false;
        }
        m_impl->prefCap = prefBytes;
    }
    rc = m_impl->api.pfnEnqueueWriteBuffer(m_impl->queue, m_impl->prefBuf, CL_FALSE, 0, prefBytes,
                                           const_cast<int*>(pref2d), 0, nullptr, nullptr);
    if (rc != CL_SUCCESS) {
        m_lastError = std::string("环形覆盖前缀表上传失败: ") + clErrorText(rc);
        if (err) *err = m_lastError;
        return false;
    }
    cl_mem dPref = m_impl->prefBuf;
    cl_mem dOut = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_WRITE_ONLY, outBytes, nullptr, &rc);
    if (!dOut || rc != CL_SUCCESS) {
        m_impl->api.pfnReleaseMemObject(dPref);
        m_lastError = std::string("环形覆盖输出缓冲创建失败: ") + clErrorText(rc);
        if (err) *err = m_lastError;
        return false;
    }

    const auto setArg = [&](cl_uint idx, size_t sz, const void* v) {
        rc = m_impl->api.pfnSetKernelArg(k, idx, sz, v);
        return rc == CL_SUCCESS;
    };
    bool ok = setArg(0, sizeof(cl_mem), &dPref) && setArg(1, sizeof(int), &w) &&
              setArg(2, sizeof(int), &h) && setArg(3, sizeof(int), &originX) &&
              setArg(4, sizeof(int), &originZ) && setArg(5, sizeof(int), &step) &&
              setArg(6, sizeof(int), &nx) && setArg(7, sizeof(int), &nz) &&
              setArg(8, sizeof(int), &firstX) && setArg(9, sizeof(int), &firstZ) &&
              setArg(10, sizeof(int), &innerRadius) && setArg(11, sizeof(int), &outerRadius) &&
              setArg(12, sizeof(cl_mem), &dOut);
    if (ok) {
        const size_t global = outCount;
        rc = m_impl->api.pfnEnqueueNDRangeKernel(m_impl->queue, k, 1, nullptr, &global, nullptr, 0,
                                                 nullptr, nullptr);
        ok = (rc == CL_SUCCESS);
    }
    if (ok) {
        out.resize(outCount);
        rc = m_impl->api.pfnEnqueueReadBuffer(m_impl->queue, dOut, CL_TRUE, 0, outBytes, out.data(), 0,
                                              nullptr, nullptr);
        ok = (rc == CL_SUCCESS);
    }
    m_impl->api.pfnReleaseMemObject(dOut);   // 前缀表缓冲常驻，不释放
    if (!ok) {
        m_lastError = std::string("环形覆盖计算失败: ") + clErrorText(rc);
        if (err) *err = m_lastError;
        return false;
    }
    return true;
}

bool GpuSession::windowScores(const uint64_t* slimeWords, int wpr, const int64_t* chunkWeights,
                               int regionMinCX, int regionMinCZ, int regionW, int regionH,
                               int nxMin, int nxMax, int nzMin, int nzMax, int windowHalf,
                               std::vector<int64_t>& out, std::string* err)
{
    out.clear();
    if (!m_ready || !m_impl || !m_impl->kWindowScores) {
        if (err) *err = "GPU 窗口得分内核不可用";
        return false;
    }
    if (!slimeWords || !chunkWeights || wpr <= 0 || regionW <= 0 || regionH <= 0 ||
        nxMax < nxMin || nzMax < nzMin || windowHalf <= 0) {
        if (err) *err = "GPU 窗口得分参数非法";
        return false;
    }
    const int nxCount = nxMax - nxMin + 1;
    const int nzCount = nzMax - nzMin + 1;
    const size_t count = static_cast<size_t>(nxCount) * static_cast<size_t>(nzCount);
    // v3.15.3：候选上限改为按显存自适应（原硬编码 8M 会把中大范围静默退回 CPU 前缀和
    // 评分）。规划器侧也会先用同一公式判断并记录原因；这里保留第二道防线，直接调用时
    // 也给出明确错误而不是悄悄失败。显存未知 → 沿用旧 8M 保守上限。
    const int64_t cells = static_cast<int64_t>(regionW) * static_cast<int64_t>(regionH);
    const int64_t candidateLimit =
        slime::multiFarmGpuScoreCandidateLimit(m_device.globalMemBytes, cells);
    if (count == 0 || static_cast<int64_t>(count) > candidateLimit) {
        if (err) {
            *err = "GPU 窗口得分候选过多（" + std::to_string(count) + " > " +
                   std::to_string(candidateLimit) + "，显存自适应上限）";
        }
        return false;
    }
    const size_t wordBytes = static_cast<size_t>(wpr) * static_cast<size_t>(regionH) * sizeof(uint64_t);
    const size_t weightBytes = static_cast<size_t>(regionW) * static_cast<size_t>(regionH) * sizeof(int64_t);
    const size_t outBytes = count * sizeof(int64_t);

    std::lock_guard<std::mutex> lock(m_impl->mu);
    cl_int rc = CL_SUCCESS;
    cl_mem dWords = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR,
                                                wordBytes, const_cast<uint64_t*>(slimeWords), &rc);
    if (!dWords || rc != CL_SUCCESS) {
        if (dWords) m_impl->api.pfnReleaseMemObject(dWords);
        if (err) *err = std::string("GPU 窗口得分创建位图缓冲失败: ") + clErrorText(rc);
        return false;
    }
    cl_mem dWeights = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR,
                                                  weightBytes, const_cast<int64_t*>(chunkWeights), &rc);
    cl_mem dOut = nullptr;
    if (!dWeights || rc != CL_SUCCESS) {
        m_impl->api.pfnReleaseMemObject(dWords);
        if (dWeights) m_impl->api.pfnReleaseMemObject(dWeights);
        if (err) *err = std::string("GPU 窗口得分创建权重缓冲失败: ") + clErrorText(rc);
        return false;
    }
    dOut = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_WRITE_ONLY, outBytes, nullptr, &rc);
    if (!dOut || rc != CL_SUCCESS) {
        m_impl->api.pfnReleaseMemObject(dWords);
        m_impl->api.pfnReleaseMemObject(dWeights);
        if (dOut) m_impl->api.pfnReleaseMemObject(dOut);
        if (err) *err = std::string("GPU 窗口得分创建输出缓冲失败: ") + clErrorText(rc);
        return false;
    }

    cl_kernel k = m_impl->kWindowScores;
    bool ok = m_impl->api.pfnSetKernelArg(k, 0, sizeof(cl_mem), &dWords) == CL_SUCCESS &&
              m_impl->api.pfnSetKernelArg(k, 1, sizeof(cl_mem), &dWeights) == CL_SUCCESS &&
              m_impl->api.pfnSetKernelArg(k, 2, sizeof(int), &wpr) == CL_SUCCESS &&
              m_impl->api.pfnSetKernelArg(k, 3, sizeof(int), &regionMinCX) == CL_SUCCESS &&
              m_impl->api.pfnSetKernelArg(k, 4, sizeof(int), &regionMinCZ) == CL_SUCCESS &&
              m_impl->api.pfnSetKernelArg(k, 5, sizeof(int), &regionW) == CL_SUCCESS &&
              m_impl->api.pfnSetKernelArg(k, 6, sizeof(int), &regionH) == CL_SUCCESS &&
              m_impl->api.pfnSetKernelArg(k, 7, sizeof(int), &nxMin) == CL_SUCCESS &&
              m_impl->api.pfnSetKernelArg(k, 8, sizeof(int), &nzMin) == CL_SUCCESS &&
              m_impl->api.pfnSetKernelArg(k, 9, sizeof(int), &nxCount) == CL_SUCCESS &&
              m_impl->api.pfnSetKernelArg(k, 10, sizeof(int), &nzCount) == CL_SUCCESS &&
              m_impl->api.pfnSetKernelArg(k, 11, sizeof(int), &windowHalf) == CL_SUCCESS &&
              m_impl->api.pfnSetKernelArg(k, 12, sizeof(cl_mem), &dOut) == CL_SUCCESS;
    if (ok) {
        const size_t local = 64;
        const size_t global = ((count + local - 1) / local) * local;
        ok = m_impl->api.pfnEnqueueNDRangeKernel(m_impl->queue, k, 1, nullptr, &global, &local, 0,
                                                 nullptr, nullptr) == CL_SUCCESS;
    }
    if (ok) {
        out.resize(count);
        ok = m_impl->api.pfnEnqueueReadBuffer(m_impl->queue, dOut, CL_TRUE, 0, outBytes, out.data(), 0,
                                              nullptr, nullptr) == CL_SUCCESS;
    }
    m_impl->api.pfnReleaseMemObject(dWords);
    m_impl->api.pfnReleaseMemObject(dWeights);
    m_impl->api.pfnReleaseMemObject(dOut);
    if (!ok) {
        out.clear();
        if (err) *err = "GPU 窗口得分执行失败";
        return false;
    }
    return true;
}

bool GpuSession::multiFarmTopK(const int64_t* scores, int nxMin, int nzMin, int nxCount, int nzCount,
                               const int32_t* bounds, int positionCount, int poolN,
                               std::vector<int64_t>& outScores, std::vector<int32_t>& outIndices,
                               std::string* err)
{
    outScores.clear();
    outIndices.clear();
    if (!m_ready || !m_impl || !m_impl->kMultiFarmTopK) {
        if (err) *err = "GPU 多人农场 top-K 内核不可用";
        return false;
    }
    if (!scores || !bounds) {
        if (err) *err = "GPU 多人农场 top-K 参数非法：scores/bounds 为空";
        return false;
    }
    if (nxCount <= 0 || nzCount <= 0) {
        if (err) *err = "GPU 多人农场 top-K 参数非法：得分表尺寸必须为正";
        return false;
    }
    if (positionCount <= 0) {
        if (err) *err = "GPU 多人农场 top-K 参数非法：positionCount 必须为正";
        return false;
    }
    if (poolN < 1 || poolN > 64) {
        if (err) *err = "GPU 多人农场 top-K 参数非法：poolN 必须在 1..64";
        return false;
    }
    // outIndices 是 int32 的得分表 flat 索引：整张表必须能用 int32 表示。
    const int64_t tableCount = static_cast<int64_t>(nxCount) * static_cast<int64_t>(nzCount);
    if (tableCount > static_cast<int64_t>(INT32_MAX)) {
        if (err) *err = "GPU 多人农场 top-K 得分表过大：flat index 超出 int32 范围";
        return false;
    }
    const int64_t total = static_cast<int64_t>(positionCount) * static_cast<int64_t>(poolN);
    if (total <= 0 || static_cast<uint64_t>(total) > static_cast<uint64_t>(SIZE_MAX) / sizeof(int64_t)) {
        if (err) *err = "GPU 多人农场 top-K 输出规模溢出";
        return false;
    }
    const size_t scoreTableBytes = static_cast<size_t>(tableCount) * sizeof(int64_t);
    const size_t boundsBytes = static_cast<size_t>(positionCount) * 4 * sizeof(int32_t);
    const size_t scoreBytes = static_cast<size_t>(total) * sizeof(int64_t);
    const size_t indexBytes = static_cast<size_t>(total) * sizeof(int32_t);

    std::lock_guard<std::mutex> lock(m_impl->mu);
    cl_int rc = CL_SUCCESS;
    cl_mem dScores = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR,
                                                 scoreTableBytes, const_cast<int64_t*>(scores), &rc);
    if (!dScores || rc != CL_SUCCESS) {
        if (dScores) m_impl->api.pfnReleaseMemObject(dScores);
        if (err) *err = std::string("GPU 多人农场 top-K 创建得分表缓冲失败: ") + clErrorText(rc);
        return false;
    }
    cl_mem dBounds = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR,
                                                 boundsBytes, const_cast<int32_t*>(bounds), &rc);
    if (!dBounds || rc != CL_SUCCESS) {
        m_impl->api.pfnReleaseMemObject(dScores);
        if (dBounds) m_impl->api.pfnReleaseMemObject(dBounds);
        if (err) *err = std::string("GPU 多人农场 top-K 创建边界缓冲失败: ") + clErrorText(rc);
        return false;
    }
    cl_mem dOutScores = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_WRITE_ONLY, scoreBytes, nullptr, &rc);
    if (!dOutScores || rc != CL_SUCCESS) {
        m_impl->api.pfnReleaseMemObject(dScores);
        m_impl->api.pfnReleaseMemObject(dBounds);
        if (dOutScores) m_impl->api.pfnReleaseMemObject(dOutScores);
        if (err) *err = std::string("GPU 多人农场 top-K 创建得分输出缓冲失败: ") + clErrorText(rc);
        return false;
    }
    cl_mem dOutIndices = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_WRITE_ONLY, indexBytes, nullptr, &rc);
    if (!dOutIndices || rc != CL_SUCCESS) {
        m_impl->api.pfnReleaseMemObject(dScores);
        m_impl->api.pfnReleaseMemObject(dBounds);
        m_impl->api.pfnReleaseMemObject(dOutScores);
        if (dOutIndices) m_impl->api.pfnReleaseMemObject(dOutIndices);
        if (err) *err = std::string("GPU 多人农场 top-K 创建索引输出缓冲失败: ") + clErrorText(rc);
        return false;
    }

    cl_kernel k = m_impl->kMultiFarmTopK;
    const auto setArg = [&](cl_uint idx, size_t sz, const void* v) {
        rc = m_impl->api.pfnSetKernelArg(k, idx, sz, v);
        return rc == CL_SUCCESS;
    };
    bool ok = setArg(0, sizeof(cl_mem), &dScores) &&
              setArg(1, sizeof(int), &nxMin) &&
              setArg(2, sizeof(int), &nzMin) &&
              setArg(3, sizeof(int), &nxCount) &&
              setArg(4, sizeof(int), &nzCount) &&
              setArg(5, sizeof(cl_mem), &dBounds) &&
              setArg(6, sizeof(int), &positionCount) &&
              setArg(7, sizeof(int), &poolN) &&
              setArg(8, sizeof(cl_mem), &dOutScores) &&
              setArg(9, sizeof(cl_mem), &dOutIndices);
    if (ok) {
        const size_t local = 32;
        const size_t global = static_cast<size_t>(positionCount) * local;
        rc = m_impl->api.pfnEnqueueNDRangeKernel(m_impl->queue, k, 1, nullptr, &global, &local, 0,
                                                 nullptr, nullptr);
        ok = (rc == CL_SUCCESS);
    }
    if (ok) {
        outScores.resize(static_cast<size_t>(total));
        outIndices.resize(static_cast<size_t>(total));
        rc = m_impl->api.pfnEnqueueReadBuffer(m_impl->queue, dOutScores, CL_TRUE, 0, scoreBytes,
                                              outScores.data(), 0, nullptr, nullptr);
        ok = (rc == CL_SUCCESS);
    }
    if (ok) {
        rc = m_impl->api.pfnEnqueueReadBuffer(m_impl->queue, dOutIndices, CL_TRUE, 0, indexBytes,
                                              outIndices.data(), 0, nullptr, nullptr);
        ok = (rc == CL_SUCCESS);
    }
    m_impl->api.pfnReleaseMemObject(dScores);
    m_impl->api.pfnReleaseMemObject(dBounds);
    m_impl->api.pfnReleaseMemObject(dOutScores);
    m_impl->api.pfnReleaseMemObject(dOutIndices);
    if (!ok) {
        outScores.clear();
        outIndices.clear();
        if (err) *err = std::string("GPU 多人农场 top-K 执行失败: ") + clErrorText(rc);
        return false;
    }
    return true;
}

// =====================================================================================
// v3.19.x（strict-fast-eval）：快速全图档逐位置 GPU 评估（候选池 + 局域交换 + 并集评分）
// 内核 fast_eval_positions；语义/契约见 docs/planning/strict_fast_eval_gpu_notes.md。
// =====================================================================================
bool GpuSession::fastEvalPositions(const slime::FastEvalRequest& req,
                                   std::vector<int64_t>& outScores,
                                   std::vector<int32_t>& outPicks, std::vector<int32_t>& outValid,
                                   std::string* err)
{
    outScores.clear();
    outPicks.clear();
    outValid.clear();
    auto fail = [&](const std::string& why) {
        m_lastError = why;
        if (err) *err = why;
        return false;
    };
    if (!m_ready || !m_impl || !m_impl->kFastEval) return fail("GPU 快速档评估内核不可用");
    if (!req.meta) return fail("GPU 快速档评估参数非法：meta 为空");
    if (req.positionCount <= 0) return fail("GPU 快速档评估参数非法：positionCount 必须为正");
    if (req.pickStride <= 0) return fail("GPU 快速档评估参数非法：pickStride 必须为正");
    const int positionCount = req.positionCount;

    // 校验描述符、得分表与前缀覆盖范围（严格模式失败即整个计划失败，不静默越界）。
    for (int p = 0; p < positionCount; ++p) {
        const slime::FastEvalMeta& mm = req.meta[p];
        auto bad = [&](const char* what) {
            return fail("GPU 快速档评估描述符非法（position " + std::to_string(p) + "：" + what + "）");
        };
        if (mm.pick <= 0) continue;  // 宿主判定的无效位置：内核只写 valid=0
        if (mm.pick > slime::kFastEvalMaxPick || mm.poolN < 1 ||
            mm.poolN > slime::kFastEvalMaxPool || mm.poolN < mm.pick || mm.stride < 1)
            return bad("pick/poolN/stride 超出内核约束");
        if (mm.nMaxX < mm.nMinX || mm.nMaxZ < mm.nMinZ) return bad("候选包围盒反向");
        if (mm.scoreNxCount <= 0 || mm.scoreOff < 0) return bad("得分表几何非法");
        if (mm.nMinX < mm.scoreNxMin || mm.nMinZ < mm.scoreNzMin) return bad("候选越出得分表原点");
        const int64_t maxScoreIndex =
            static_cast<int64_t>(mm.scoreOff) +
            static_cast<int64_t>(mm.nMaxZ - mm.scoreNzMin) * mm.scoreNxCount +
            static_cast<int64_t>(mm.nMaxX - mm.scoreNxMin);
        if (maxScoreIndex >= req.scoreCount) return bad("得分表覆盖不足");
        if (mm.prefW <= 0 || mm.prefH <= 0 || mm.prefOff < 0) return bad("前缀几何非法");
        const int64_t prefLen =
            (static_cast<int64_t>(mm.prefW) + 1) * (static_cast<int64_t>(mm.prefH) + 1);
        if (static_cast<int64_t>(mm.prefOff) + prefLen > req.prefixCount)
            return bad("子格前缀覆盖不足");
        // 候选窗口（子格 [nx-16,nx+16)）必须落在前缀范围内（数学上恒成立；防御性校验）。
        if (static_cast<int64_t>(mm.nMinX) - 16 - mm.prefBaseX < 0 ||
            static_cast<int64_t>(mm.nMaxX) + 16 - mm.prefBaseX > mm.prefW ||
            static_cast<int64_t>(mm.nMinZ) - 16 - mm.prefBaseZ < 0 ||
            static_cast<int64_t>(mm.nMaxZ) + 16 - mm.prefBaseZ > mm.prefH)
            return bad("候选窗口越出子格前缀");
    }
    if (req.scoreCount > 0 && !req.scores) return fail("GPU 快速档评估参数非法：scores 为空");
    if (req.prefixCount > 0 && !req.prefix) return fail("GPU 快速档评估参数非法：prefix 为空");
    const int64_t pickValues =
        static_cast<int64_t>(positionCount) * static_cast<int64_t>(req.pickStride) * 2;
    if (pickValues <= 0 || pickValues > static_cast<int64_t>(SIZE_MAX) / sizeof(int32_t) ||
        pickValues > static_cast<int64_t>((std::numeric_limits<int>::max)()))
        return fail("GPU 快速档评估输出规模溢出");

    std::lock_guard<std::mutex> lock(m_impl->mu);
    const auto api = &m_impl->api;
    cl_int rc = CL_SUCCESS;
    cl_mem dScores = nullptr, dPrefix = nullptr, dMeta = nullptr;
    cl_mem dOutScores = nullptr, dOutPicks = nullptr, dOutValid = nullptr;
    auto releaseAll = [&]() {
        if (dScores) api->pfnReleaseMemObject(dScores);
        if (dPrefix) api->pfnReleaseMemObject(dPrefix);
        if (dMeta) api->pfnReleaseMemObject(dMeta);
        if (dOutScores) api->pfnReleaseMemObject(dOutScores);
        if (dOutPicks) api->pfnReleaseMemObject(dOutPicks);
        if (dOutValid) api->pfnReleaseMemObject(dOutValid);
    };
    if (req.scoreCount > 0) {
        dScores = api->pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR,
                                       static_cast<size_t>(req.scoreCount) * sizeof(int64_t),
                                       const_cast<int64_t*>(req.scores), &rc);
        if (!dScores || rc != CL_SUCCESS) {
            releaseAll();
            return fail(std::string("GPU 快速档评估创建得分表缓冲失败: ") + clErrorText(rc));
        }
    }
    if (req.prefixCount > 0) {
        dPrefix = api->pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR,
                                       static_cast<size_t>(req.prefixCount) * sizeof(int64_t),
                                       const_cast<int64_t*>(req.prefix), &rc);
        if (!dPrefix || rc != CL_SUCCESS) {
            releaseAll();
            return fail(std::string("GPU 快速档评估创建子格前缀缓冲失败: ") + clErrorText(rc));
        }
    }
    const size_t metaBytes =
        static_cast<size_t>(positionCount) * sizeof(slime::FastEvalMeta);
    dMeta = api->pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR, metaBytes,
                                 const_cast<slime::FastEvalMeta*>(req.meta), &rc);
    if (!dMeta || rc != CL_SUCCESS) {
        releaseAll();
        return fail(std::string("GPU 快速档评估创建描述符缓冲失败: ") + clErrorText(rc));
    }
    dOutScores = api->pfnCreateBuffer(m_impl->ctx, CL_MEM_WRITE_ONLY,
                                      static_cast<size_t>(positionCount) * sizeof(int64_t), nullptr,
                                      &rc);
    if (dOutScores && rc == CL_SUCCESS) {
        dOutPicks = api->pfnCreateBuffer(m_impl->ctx, CL_MEM_WRITE_ONLY,
                                         static_cast<size_t>(pickValues) * sizeof(int32_t),
                                         nullptr, &rc);
    }
    if (dOutPicks && rc == CL_SUCCESS) {
        dOutValid = api->pfnCreateBuffer(m_impl->ctx, CL_MEM_WRITE_ONLY,
                                         static_cast<size_t>(positionCount) * sizeof(int32_t),
                                         nullptr, &rc);
    }
    if (!dOutScores || !dOutPicks || !dOutValid || rc != CL_SUCCESS) {
        releaseAll();
        return fail(std::string("GPU 快速档评估创建输出缓冲失败: ") + clErrorText(rc));
    }

    cl_kernel k = m_impl->kFastEval;
    const auto setArg = [&](cl_uint idx, size_t sz, const void* v) {
        rc = api->pfnSetKernelArg(k, idx, sz, v);
        return rc == CL_SUCCESS;
    };
    bool ok = setArg(0, sizeof(cl_mem), &dScores) && setArg(1, sizeof(cl_mem), &dPrefix) &&
              setArg(2, sizeof(cl_mem), &dMeta) && setArg(3, sizeof(int), &positionCount) &&
              setArg(4, sizeof(int), &req.pickStride) && setArg(5, sizeof(cl_mem), &dOutScores) &&
              setArg(6, sizeof(cl_mem), &dOutPicks) && setArg(7, sizeof(cl_mem), &dOutValid);
    if (ok) {
        const size_t local = 32;
        const size_t global = static_cast<size_t>(positionCount) * local;
        rc = api->pfnEnqueueNDRangeKernel(m_impl->queue, k, 1, nullptr, &global, &local, 0,
                                          nullptr, nullptr);
        ok = (rc == CL_SUCCESS);
    }
    if (ok) {
        outScores.resize(static_cast<size_t>(positionCount));
        outPicks.resize(static_cast<size_t>(pickValues));
        outValid.resize(static_cast<size_t>(positionCount));
        rc = api->pfnEnqueueReadBuffer(m_impl->queue, dOutScores, CL_TRUE, 0,
                                       static_cast<size_t>(positionCount) * sizeof(int64_t),
                                       outScores.data(), 0, nullptr, nullptr);
        ok = (rc == CL_SUCCESS);
    }
    if (ok) {
        rc = api->pfnEnqueueReadBuffer(m_impl->queue, dOutPicks, CL_TRUE, 0,
                                       static_cast<size_t>(pickValues) * sizeof(int32_t),
                                       outPicks.data(), 0, nullptr, nullptr);
        ok = (rc == CL_SUCCESS);
    }
    if (ok) {
        rc = api->pfnEnqueueReadBuffer(m_impl->queue, dOutValid, CL_TRUE, 0,
                                       static_cast<size_t>(positionCount) * sizeof(int32_t),
                                       outValid.data(), 0, nullptr, nullptr);
        ok = (rc == CL_SUCCESS);
    }
    releaseAll();
    if (!ok) {
        outScores.clear();
        outPicks.clear();
        outValid.clear();
        return fail(std::string("GPU 快速档评估执行失败: ") + clErrorText(rc));
    }
    return true;
}


// =====================================================================================
// v3.19.y（strict-mf-local）：多人农场 GPU 局域交换 + 精确并集评分
//
// 三个内核（全部在主 slime program 中）：
//   multi_farm_micro_prefix_rows / _cols：
//     从打包史莱姆位图 + 1e9 权重网格在 GPU 上构建 8 格微格权重前缀，取值与 CPU
//     buildMicrocellWeightPrefix 逐位一致（微格 = 64*w，仅当 slime && w>0）。
//   multi_farm_local_search：
//     每位置一个 work-item，按 CPU 完全相同的贪心交换规则（初始池槽 0..pick-1；两趟；
//     si/ci 升序；仅 v > best 才提交并结束本趟）求局部最优；并集得分由扫描线分解成
//     互不相交矩形后查前缀得到（任意 K 精确，与 CPU 容斥/掩码逐位同值）。
// 每次调用都重建微格前缀（显存按需分配，调用结束即释放），批次数很少，开销可忽略。
// =====================================================================================
bool GpuSession::multiFarmLocalSearch(const slime::MultiFarmLocalSearchRequest& req,
                                      std::vector<int64_t>& outScores,
                                      std::vector<int32_t>& outPicks, std::string* err)
{
    outScores.clear();
    outPicks.clear();
    auto fail = [&](const std::string& why) {
        m_lastError = why;
        if (err) *err = why;
        return false;
    };
    if (!m_ready || !m_impl || !m_impl->kMultiFarmMicroPrefixRows ||
        !m_impl->kMultiFarmMicroPrefixCols || !m_impl->kMultiFarmLocalSearch)
        return fail("GPU 多人农场局域交换内核不可用");
    if (!req.slimeWords || !req.chunkWeights || !req.poolIndices)
        return fail("GPU 多人农场局域交换参数非法：输入指针为空");
    if (req.regionW <= 0 || req.regionH <= 0 || req.wpr <= 0 || req.nxCount <= 0 ||
        req.regionW > (INT_MAX - 1) / 2 || req.regionH > (INT_MAX - 1) / 2)
        return fail("GPU 多人农场局域交换参数非法：网格/得分表尺寸非法");
    if (req.positionCount <= 0 || req.pick < 1 || req.pick > 32 || req.poolN < req.pick ||
        req.poolN > 64)
        return fail("GPU 多人农场局域交换参数非法：positionCount/pick/poolN 越界");
    const int microW = 2 * req.regionW;
    const int microH = 2 * req.regionH;
    const int stride = microW + 1;
    const uint64_t prefixCells =
        static_cast<uint64_t>(microH + 1) * static_cast<uint64_t>(stride);
    if (prefixCells > static_cast<uint64_t>(SIZE_MAX / sizeof(int64_t)))
        return fail("GPU 多人农场局域交换：微格前缀规模溢出");
    const size_t prefixBytes = static_cast<size_t>(prefixCells) * sizeof(int64_t);
    if (m_device.globalMemBytes > 0 && prefixBytes > m_device.globalMemBytes)
        return fail("GPU 多人农场局域交换：微格前缀需要 " + std::to_string(prefixBytes) +
                    " 字节，超过可用显存");
    const int64_t poolTotal = static_cast<int64_t>(req.positionCount) * req.poolN;
    const int64_t pickTotal = static_cast<int64_t>(req.positionCount) * req.pick;
    if (poolTotal <= 0 || pickTotal <= 0 ||
        static_cast<uint64_t>(poolTotal) > static_cast<uint64_t>(SIZE_MAX / sizeof(int32_t)) ||
        static_cast<uint64_t>(pickTotal) > static_cast<uint64_t>(SIZE_MAX / sizeof(int32_t)))
        return fail("GPU 多人农场局域交换：输出规模溢出");
    const size_t wordsBytes =
        static_cast<size_t>(req.wpr) * static_cast<size_t>(req.regionH) * sizeof(uint64_t);
    const size_t weightsBytes =
        static_cast<size_t>(req.regionW) * static_cast<size_t>(req.regionH) * sizeof(int64_t);
    const size_t poolBytes = static_cast<size_t>(poolTotal) * sizeof(int32_t);
    const size_t outScoreBytes = static_cast<size_t>(req.positionCount) * sizeof(int64_t);
    const size_t outPickBytes = static_cast<size_t>(pickTotal) * sizeof(int32_t);

    std::lock_guard<std::mutex> lock(m_impl->mu);
    cl_int rc = CL_SUCCESS;
    cl_mem dWords = nullptr;
    cl_mem dWeights = nullptr;
    cl_mem dPref = nullptr;
    cl_mem dPool = nullptr;
    cl_mem dOutScores = nullptr;
    cl_mem dOutPicks = nullptr;
    const auto releaseAll = [&]() {
        cl_mem bufs[] = {dWords, dWeights, dPref, dPool, dOutScores, dOutPicks};
        for (cl_mem m : bufs)
            if (m) m_impl->api.pfnReleaseMemObject(m);
    };
    dWords = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR,
                                         wordsBytes, const_cast<uint64_t*>(req.slimeWords), &rc);
    if (!dWords || rc != CL_SUCCESS) {
        releaseAll();
        return fail(std::string("GPU 多人农场局域交换创建史莱姆位图缓冲失败: ") + clErrorText(rc));
    }
    dWeights = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR,
                                           weightsBytes, const_cast<int64_t*>(req.chunkWeights), &rc);
    if (!dWeights || rc != CL_SUCCESS) {
        releaseAll();
        return fail(std::string("GPU 多人农场局域交换创建权重缓冲失败: ") + clErrorText(rc));
    }
    dPref = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_WRITE, prefixBytes, nullptr, &rc);
    if (!dPref || rc != CL_SUCCESS) {
        releaseAll();
        return fail(std::string("GPU 多人农场局域交换创建微格前缀缓冲失败: ") + clErrorText(rc));
    }
    dPool = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR,
                                        poolBytes, const_cast<int32_t*>(req.poolIndices), &rc);
    if (!dPool || rc != CL_SUCCESS) {
        releaseAll();
        return fail(std::string("GPU 多人农场局域交换创建候选池缓冲失败: ") + clErrorText(rc));
    }
    dOutScores =
        m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_WRITE_ONLY, outScoreBytes, nullptr, &rc);
    if (!dOutScores || rc != CL_SUCCESS) {
        releaseAll();
        return fail(std::string("GPU 多人农场局域交换创建得分输出缓冲失败: ") + clErrorText(rc));
    }
    dOutPicks =
        m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_WRITE_ONLY, outPickBytes, nullptr, &rc);
    if (!dOutPicks || rc != CL_SUCCESS) {
        releaseAll();
        return fail(std::string("GPU 多人农场局域交换创建选择输出缓冲失败: ") + clErrorText(rc));
    }

    const auto setArg = [&](cl_kernel k, cl_uint idx, size_t sz, const void* v) -> bool {
        const cl_int r = m_impl->api.pfnSetKernelArg(k, idx, sz, v);
        if (r != CL_SUCCESS) rc = r;
        return r == CL_SUCCESS;
    };
    auto enqueue = [&](cl_kernel k, size_t global, size_t local) -> bool {
        const cl_int r = m_impl->api.pfnEnqueueNDRangeKernel(m_impl->queue, k, 1, nullptr, &global,
                                                             local ? &local : nullptr, 0, nullptr,
                                                             nullptr);
        if (r != CL_SUCCESS) rc = r;
        return r == CL_SUCCESS;
    };

    int argWpr = req.wpr;
    int argRegionW = req.regionW;
    int argRegionH = req.regionH;
    int argMicroW = microW;
    int argMicroH = microH;
    int argStride = stride;
    int argRegionMinCX = req.regionMinCX;
    int argRegionMinCZ = req.regionMinCZ;
    int argNxMin = req.nxMin;
    int argNzMin = req.nzMin;
    int argNxCount = req.nxCount;
    int argPositions = req.positionCount;
    int argPick = req.pick;
    int argPoolN = req.poolN;

    bool ok = true;
    // 1) 行前缀：每个 chunk 行写两条相同的微格行（微格行 2*lz+1 / 2*lz+2），gid 0 清零首行。
    {
        cl_kernel k = m_impl->kMultiFarmMicroPrefixRows;
        ok = setArg(k, 0, sizeof(cl_mem), &dWords) && setArg(k, 1, sizeof(int), &argWpr) &&
             setArg(k, 2, sizeof(cl_mem), &dWeights) && setArg(k, 3, sizeof(int), &argRegionW) &&
             setArg(k, 4, sizeof(int), &argRegionH) && setArg(k, 5, sizeof(cl_mem), &dPref) &&
             enqueue(k, static_cast<size_t>(req.regionH) + 1, 0);
    }
    // 2) 列扫描：把行前缀累加成二维前缀。
    if (ok) {
        cl_kernel k = m_impl->kMultiFarmMicroPrefixCols;
        ok = setArg(k, 0, sizeof(cl_mem), &dPref) && setArg(k, 1, sizeof(int), &argMicroH) &&
             setArg(k, 2, sizeof(int), &argStride) && enqueue(k, static_cast<size_t>(stride), 0);
    }
    // 3) 每位置一个 work-item：贪心局域交换 + 扫描线精确并集得分。
    if (ok) {
        cl_kernel k = m_impl->kMultiFarmLocalSearch;
        ok = setArg(k, 0, sizeof(cl_mem), &dPref) && setArg(k, 1, sizeof(int), &argStride) &&
             setArg(k, 2, sizeof(int), &argMicroW) && setArg(k, 3, sizeof(int), &argMicroH) &&
             setArg(k, 4, sizeof(int), &argRegionMinCX) &&
             setArg(k, 5, sizeof(int), &argRegionMinCZ) && setArg(k, 6, sizeof(cl_mem), &dPool) &&
             setArg(k, 7, sizeof(int), &argNxMin) && setArg(k, 8, sizeof(int), &argNzMin) &&
             setArg(k, 9, sizeof(int), &argNxCount) && setArg(k, 10, sizeof(int), &argPositions) &&
             setArg(k, 11, sizeof(int), &argPick) && setArg(k, 12, sizeof(int), &argPoolN) &&
             setArg(k, 13, sizeof(cl_mem), &dOutScores) &&
             setArg(k, 14, sizeof(cl_mem), &dOutPicks) &&
             enqueue(k, static_cast<size_t>(req.positionCount), 0);
    }
    if (ok) {
        outScores.resize(static_cast<size_t>(req.positionCount));
        outPicks.resize(static_cast<size_t>(pickTotal));
        cl_int rr = m_impl->api.pfnEnqueueReadBuffer(m_impl->queue, dOutScores, CL_TRUE, 0,
                                                     outScoreBytes, outScores.data(), 0, nullptr,
                                                     nullptr);
        if (rr != CL_SUCCESS) {
            rc = rr;
            ok = false;
        }
        if (ok) {
            rr = m_impl->api.pfnEnqueueReadBuffer(m_impl->queue, dOutPicks, CL_TRUE, 0, outPickBytes,
                                                  outPicks.data(), 0, nullptr, nullptr);
            if (rr != CL_SUCCESS) {
                rc = rr;
                ok = false;
            }
        }
    }
    releaseAll();
    if (!ok) {
        outScores.clear();
        outPicks.clear();
        return fail(std::string("GPU 多人农场局域交换执行失败: ") + clErrorText(rc));
    }
    return true;
}

// =====================================================================================
// v3.19.x（strict-biome）：Java 1.18+ 群系权重网格（GPU）
//
// 独立 biome_weights_grid kernel；输入是 per-seed noise/spline/btree 表
// （由 GpuBiome 从 cubiomes 打包）与 256 项 1e9 定点权重 LUT。输出逐格等于
// CPU 回调 llround(spawnWeight(biomeAtY(bx, weightY, bz, scale), platform)*1e9)。
// 同一 seed/version/worldgen/platform 的 per-seed 表与 LUT 缓存在会话内复用；
// 输出缓冲按需增长。调用与其它 GpuSession 接口一样由 m_impl->mu 串行化。
// =====================================================================================
bool GpuSession::chunkWeights(const slime::ChunkWeightRequest& req, std::vector<int64_t>& out,
                              std::string* err)
{
    out.clear();
    auto fail = [&](const std::string& why) {
        m_lastError = why;
        if (err) *err = why;
        return false;
    };
    if (!m_ready || !m_impl) return fail("GPU 会话未就绪，无法生成群系权重");
    if (!m_impl->kBiomeWeights || !m_impl->biomeProgram) {
        return fail("GPU 群系权重内核不可用（需要 cl_khr_fp64 的设备）" +
                    (m_impl->biomeBuildError.empty() ? std::string()
                                                     : ": " + m_impl->biomeBuildError));
    }
    if (req.w <= 0 || req.h <= 0) return fail("GPU 群系权重网格尺寸非法");
    if (req.scale != 1 && req.scale != 4)
        return fail("GPU 群系权重只支持 scale 1 或 4（收到 " + std::to_string(req.scale) + "）");
    if (req.worldGenType < 0 || req.worldGenType > 2)
        return fail("GPU 群系权重 worldGenType 非法");
    if (req.worldGenType == 2 && (req.singleBiomeId < 0 || req.singleBiomeId > 255))
        return fail("GPU 群系权重 singleBiomeId 非法");
    if (req.stepX <= 0 || req.stepZ <= 0) return fail("GPU 群系权重步长必须为正");
    const int64_t cells64 = static_cast<int64_t>(req.w) * static_cast<int64_t>(req.h);
    if (cells64 <= 0 || cells64 > static_cast<int64_t>((std::numeric_limits<int>::max)()))
        return fail("GPU 群系权重网格过大");
    {
        const int64_t lx = static_cast<int64_t>(req.originBlockX) +
                           static_cast<int64_t>(req.w - 1) * static_cast<int64_t>(req.stepX);
        const int64_t lz = static_cast<int64_t>(req.originBlockZ) +
                           static_cast<int64_t>(req.h - 1) * static_cast<int64_t>(req.stepZ);
        const int64_t lo = (std::numeric_limits<int>::min)();
        const int64_t hi = (std::numeric_limits<int>::max)();
        if (req.originBlockX < lo || req.originBlockX > hi || req.originBlockZ < lo ||
            req.originBlockZ > hi || lx < lo || lx > hi || lz < lo || lz > hi)
            return fail("GPU 群系权重方块坐标越界 int32");
    }

    std::lock_guard<std::mutex> lock(m_impl->mu);
    const size_t cells = static_cast<size_t>(cells64);
    const size_t outBytes = cells * sizeof(cl_long);

    const bool cacheHit = m_impl->biomeCacheValid &&
                          m_impl->biomeJavaVersionId == req.javaVersionId &&
                          m_impl->biomeSeed == req.seed &&
                          m_impl->biomeWorldGenType == req.worldGenType &&
                          m_impl->biomeSingleBiomeId == req.singleBiomeId &&
                          m_impl->biomeWeightPlatform == req.weightPlatform;
    if (!cacheHit) {
        m_impl->biomeCacheValid = false;
        for (cl_mem& m : m_impl->biomeBuf) {
            if (m) m_impl->api.pfnReleaseMemObject(m);
            m = nullptr;
        }
        BiomeGpuData data;
        std::string berr;
        if (!buildBiomeGpuData(req, data, &berr))
            return fail("构建 GPU 群系权重表失败: " + berr);

        // 空表（single-biome 不需要 noise/spline/btree）用 4 字节占位，kernel 不会读取。
        auto mk = [&](cl_mem_flags fl, size_t bytes, const void* ptr) -> cl_mem {
            cl_int rc = CL_SUCCESS;
            if (bytes == 0) {
                static const uint32_t dummy = 0;
                return m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR,
                                                   4, const_cast<uint32_t*>(&dummy), &rc);
            }
            return m_impl->api.pfnCreateBuffer(m_impl->ctx, fl | CL_MEM_COPY_HOST_PTR, bytes,
                                               const_cast<void*>(ptr), &rc);
        };
        cl_mem b[13] = {};
        b[0] = mk(CL_MEM_READ_ONLY, data.octData.size() * sizeof(double), data.octData.data());
        b[1] = mk(CL_MEM_READ_ONLY, data.perm.size(), data.perm.data());
        b[2] = mk(CL_MEM_READ_ONLY, data.permH2.size(), data.permH2.data());
        b[3] = mk(CL_MEM_READ_ONLY, data.octStart.size() * sizeof(int32_t), data.octStart.data());
        b[4] = mk(CL_MEM_READ_ONLY, data.octCount.size() * sizeof(int32_t), data.octCount.data());
        b[5] = mk(CL_MEM_READ_ONLY, data.noiseAmp.size() * sizeof(double), data.noiseAmp.data());
        b[6] = mk(CL_MEM_READ_ONLY, data.splLoc.size() * sizeof(float), data.splLoc.data());
        b[7] = mk(CL_MEM_READ_ONLY, data.splDer.size() * sizeof(float), data.splDer.data());
        b[8] = mk(CL_MEM_READ_ONLY, data.splMeta.size() * sizeof(int32_t), data.splMeta.data());
        b[9] = mk(CL_MEM_READ_ONLY, data.btSteps.size() * sizeof(uint32_t), data.btSteps.data());
        b[10] = mk(CL_MEM_READ_ONLY, data.btParam.size() * sizeof(int32_t), data.btParam.data());
        b[11] = mk(CL_MEM_READ_ONLY, data.btNodes.size() * sizeof(uint64_t), data.btNodes.data());
        b[12] = mk(CL_MEM_READ_ONLY, data.weightLut.size() * sizeof(int64_t), data.weightLut.data());
        bool ok = true;
        for (cl_mem m : b)
            if (!m) ok = false;
        if (!ok) {
            for (cl_mem m : b)
                if (m) m_impl->api.pfnReleaseMemObject(m);
            return fail("GPU 群系权重表缓冲分配失败（显存不足？）");
        }
        for (int i = 0; i < 13; ++i) m_impl->biomeBuf[i] = b[i];
        m_impl->biomeJavaVersionId = req.javaVersionId;
        m_impl->biomeSeed = req.seed;
        m_impl->biomeWorldGenType = req.worldGenType;
        m_impl->biomeSingleBiomeId = req.singleBiomeId;
        m_impl->biomeWeightPlatform = req.weightPlatform;
        m_impl->biomeCacheValid = true;
        // kernel 标量参数（非 per-call 几何部分）随缓存保存，避免下次重新打包。
        m_impl->biomeBtLen = data.btLen;
        m_impl->biomeBtOrder = data.btOrder;
        m_impl->biomeBtPlus1 = data.btPlus1;
        m_impl->biomeSplRoot = data.splRoot;
        m_impl->biomeVoronoiSha = data.voronoiSha;
        m_impl->biomeSingleIdArg = data.singleBiomeId;
    }

    if (m_impl->biomeOutCap < outBytes || !m_impl->biomeOutBuf) {
        if (m_impl->biomeOutBuf) {
            m_impl->api.pfnReleaseMemObject(m_impl->biomeOutBuf);
            m_impl->biomeOutBuf = nullptr;
            m_impl->biomeOutCap = 0;
        }
        cl_int rc = CL_SUCCESS;
        m_impl->biomeOutBuf = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_WRITE_ONLY,
                                                          outBytes, nullptr, &rc);
        if (!m_impl->biomeOutBuf || rc != CL_SUCCESS) {
            if (m_impl->biomeOutBuf) {
                m_impl->api.pfnReleaseMemObject(m_impl->biomeOutBuf);
                m_impl->biomeOutBuf = nullptr;
            }
            return fail(std::string("GPU 群系权重输出缓冲分配失败: ") + clErrorText(rc));
        }
        m_impl->biomeOutCap = outBytes;
    }

    cl_kernel k = m_impl->kBiomeWeights;
    cl_int rc = CL_SUCCESS;
    cl_uint ai = 0;
    auto argMem = [&](cl_mem m) {
        rc = m_impl->api.pfnSetKernelArg(k, ai++, sizeof(cl_mem), &m);
        return rc == CL_SUCCESS;
    };
    auto argInt = [&](cl_int v) {
        rc = m_impl->api.pfnSetKernelArg(k, ai++, sizeof(cl_int), &v);
        return rc == CL_SUCCESS;
    };
    auto argULong = [&](cl_ulong v) {
        rc = m_impl->api.pfnSetKernelArg(k, ai++, sizeof(cl_ulong), &v);
        return rc == CL_SUCCESS;
    };
    bool ok = argMem(m_impl->biomeOutBuf) && argMem(m_impl->biomeBuf[12]) &&
              argMem(m_impl->biomeBuf[0]) && argMem(m_impl->biomeBuf[1]) &&
              argMem(m_impl->biomeBuf[2]) && argMem(m_impl->biomeBuf[3]) &&
              argMem(m_impl->biomeBuf[4]) && argMem(m_impl->biomeBuf[5]) &&
              argMem(m_impl->biomeBuf[6]) && argMem(m_impl->biomeBuf[7]) &&
              argMem(m_impl->biomeBuf[8]) && argMem(m_impl->biomeBuf[9]) &&
              argMem(m_impl->biomeBuf[10]) && argMem(m_impl->biomeBuf[11]);
    ok = ok && argInt(static_cast<cl_int>(m_impl->biomeBtLen)) &&
         argInt(static_cast<cl_int>(m_impl->biomeBtOrder)) &&
         argInt(static_cast<cl_int>(m_impl->biomeBtPlus1)) &&
         argInt(static_cast<cl_int>(m_impl->biomeSplRoot)) &&
         argULong(static_cast<cl_ulong>(m_impl->biomeVoronoiSha)) &&
         argInt(static_cast<cl_int>(req.originBlockX)) &&
         argInt(static_cast<cl_int>(req.originBlockZ)) &&
         argInt(static_cast<cl_int>(req.weightY)) &&
         argInt(static_cast<cl_int>(req.w)) &&
         argInt(static_cast<cl_int>(req.h)) &&
         argInt(static_cast<cl_int>(req.stepX)) &&
         argInt(static_cast<cl_int>(req.stepZ)) &&
         argInt(static_cast<cl_int>(req.scale)) &&
         argInt(static_cast<cl_int>(m_impl->biomeSingleIdArg));
    if (!ok) return fail(std::string("GPU 群系权重 clSetKernelArg 失败: ") + clErrorText(rc));

    const size_t local = (std::min<size_t>)(64, m_device.maxWorkGroupSize ? m_device.maxWorkGroupSize : 64);
    const size_t localSafe = local ? local : 1;
    const size_t global = ((cells + localSafe - 1) / localSafe) * localSafe;
    rc = m_impl->api.pfnEnqueueNDRangeKernel(m_impl->queue, k, 1, nullptr, &global, &localSafe,
                                              0, nullptr, nullptr);
    if (rc == CL_SUCCESS) rc = m_impl->api.pfnFinish(m_impl->queue);
    if (rc != CL_SUCCESS) return fail(std::string("GPU 群系权重 kernel 执行失败: ") + clErrorText(rc));

    out.resize(cells);
    rc = m_impl->api.pfnEnqueueReadBuffer(m_impl->queue, m_impl->biomeOutBuf, CL_TRUE, 0, outBytes,
                                          out.data(), 0, nullptr, nullptr);
    if (rc == CL_SUCCESS) rc = m_impl->api.pfnFinish(m_impl->queue);
    if (rc != CL_SUCCESS) {
        out.clear();
        return fail(std::string("GPU 群系权重回读失败: ") + clErrorText(rc));
    }
    if (err) err->clear();
    return true;
}

bool GpuSession::sampleRingScores(bool bedrock, int64_t worldSeed, const int32_t* centers, int count,
                                  int k, int kk, const int32_t* kernel, std::vector<int32_t>& out,
                                  std::string* err)
{
    out.clear();
    if (!m_ready || !m_impl || !m_impl->kSampleRing) {
        if (err) *err = "GPU 采样内核不可用";
        return false;
    }
    if (!centers || count <= 0 || k < 0 || kk != 2 * k + 1 || !kernel) {
        if (err) *err = "GPU 采样参数非法";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_impl->mu);
    cl_int rc = CL_SUCCESS;
    const size_t centerBytes = static_cast<size_t>(count) * 2 * sizeof(cl_int);
    const size_t kernelBytes = static_cast<size_t>(kk) * static_cast<size_t>(kk) * sizeof(cl_int);
    const size_t outBytes = static_cast<size_t>(count) * sizeof(cl_int);
    cl_mem dCenters = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR,
                                                  centerBytes, const_cast<int32_t*>(centers), &rc);
    cl_mem dKernel = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR,
                                                 kernelBytes, const_cast<int32_t*>(kernel), &rc);
    cl_mem dOut = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_WRITE_ONLY, outBytes, nullptr, &rc);
    if (!dCenters || !dKernel || !dOut) {
        if (dCenters) m_impl->api.pfnReleaseMemObject(dCenters);
        if (dKernel) m_impl->api.pfnReleaseMemObject(dKernel);
        if (dOut) m_impl->api.pfnReleaseMemObject(dOut);
        if (err) *err = "GPU 采样缓冲分配失败";
        return false;
    }
    const int version = bedrock ? 1 : 0;
    const cl_long seed64 = static_cast<cl_long>(worldSeed);
    cl_int ok = CL_SUCCESS;
    ok |= m_impl->api.pfnSetKernelArg(m_impl->kSampleRing, 0, sizeof(version), &version);
    ok |= m_impl->api.pfnSetKernelArg(m_impl->kSampleRing, 1, sizeof(seed64), &seed64);
    ok |= m_impl->api.pfnSetKernelArg(m_impl->kSampleRing, 2, sizeof(cl_mem), &dCenters);
    ok |= m_impl->api.pfnSetKernelArg(m_impl->kSampleRing, 3, sizeof(cl_mem), &dKernel);
    ok |= m_impl->api.pfnSetKernelArg(m_impl->kSampleRing, 4, sizeof(k), &k);
    ok |= m_impl->api.pfnSetKernelArg(m_impl->kSampleRing, 5, sizeof(kk), &kk);
    ok |= m_impl->api.pfnSetKernelArg(m_impl->kSampleRing, 6, sizeof(cl_mem), &dOut);
    ok |= m_impl->api.pfnSetKernelArg(m_impl->kSampleRing, 7, sizeof(count), &count);
    const size_t global = static_cast<size_t>(count);
    if (ok == CL_SUCCESS)
        ok = m_impl->api.pfnEnqueueNDRangeKernel(m_impl->queue, m_impl->kSampleRing, 1, nullptr, &global,
                                                 nullptr, 0, nullptr, nullptr);
    if (ok == CL_SUCCESS) {
        out.resize(static_cast<size_t>(count));
        ok = m_impl->api.pfnEnqueueReadBuffer(m_impl->queue, dOut, CL_TRUE, 0, outBytes, out.data(), 0,
                                              nullptr, nullptr);
    }
    m_impl->api.pfnReleaseMemObject(dCenters);
    m_impl->api.pfnReleaseMemObject(dKernel);
    m_impl->api.pfnReleaseMemObject(dOut);
    if (ok != CL_SUCCESS) {
        out.clear();
        if (err) *err = std::string("GPU 采样执行失败: ") + clErrorText(ok);
        return false;
    }
    return true;
}

// v3.19.0（strict-ring-weighted）：加权环形采样 —— 与 sampleRingScores 相同的 centers/kernel，
// 但每个命中区块再乘以其千分比权重（int32 表，可为逐区块表或粗粒度群系网格）。
bool GpuSession::sampleRingScoresWeighted(bool bedrock, int64_t worldSeed, const int32_t* centers,
                                          int count, int k, int kk, const int32_t* kernel,
                                          const int32_t* weightMilli, int weightStepBlocks,
                                          int weightOriginGX, int weightOriginGZ, int weightW,
                                          int weightH, int defaultWeightMilli,
                                          std::vector<int32_t>& outBlocks,
                                          std::vector<int32_t>& outWsum, std::string* err)
{
    outBlocks.clear();
    outWsum.clear();
    if (!m_ready || !m_impl || !m_impl->kSampleRingWeighted) {
        if (err) *err = "GPU 加权采样内核不可用（sample_ring_scores_weighted）";
        return false;
    }
    if (!centers || count <= 0 || k < 0 || kk != 2 * k + 1 || !kernel || !weightMilli ||
        weightStepBlocks <= 0 || weightW <= 0 || weightH <= 0) {
        if (err) *err = "GPU 加权采样参数非法";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_impl->mu);
    cl_int rc = CL_SUCCESS;
    const size_t centerBytes = static_cast<size_t>(count) * 2 * sizeof(cl_int);
    const size_t kernelBytes = static_cast<size_t>(kk) * static_cast<size_t>(kk) * sizeof(cl_int);
    const size_t weightBytes = static_cast<size_t>(weightW) * static_cast<size_t>(weightH) * sizeof(cl_int);
    const size_t outBytes = static_cast<size_t>(count) * sizeof(cl_int);
    cl_mem dCenters = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR,
                                                  centerBytes, const_cast<int32_t*>(centers), &rc);
    cl_mem dKernel = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR,
                                                 kernelBytes, const_cast<int32_t*>(kernel), &rc);
    cl_mem dWeights = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR,
                                                  weightBytes, const_cast<int32_t*>(weightMilli), &rc);
    cl_mem dOutBlocks = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_WRITE_ONLY, outBytes, nullptr, &rc);
    cl_mem dOutWsum = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_WRITE_ONLY, outBytes, nullptr, &rc);
    if (!dCenters || !dKernel || !dWeights || !dOutBlocks || !dOutWsum) {
        if (dCenters) m_impl->api.pfnReleaseMemObject(dCenters);
        if (dKernel) m_impl->api.pfnReleaseMemObject(dKernel);
        if (dWeights) m_impl->api.pfnReleaseMemObject(dWeights);
        if (dOutBlocks) m_impl->api.pfnReleaseMemObject(dOutBlocks);
        if (dOutWsum) m_impl->api.pfnReleaseMemObject(dOutWsum);
        if (err) *err = "GPU 加权采样缓冲分配失败";
        return false;
    }
    const int version = bedrock ? 1 : 0;
    const cl_long seed64 = static_cast<cl_long>(worldSeed);
    cl_int ok = CL_SUCCESS;
    ok |= m_impl->api.pfnSetKernelArg(m_impl->kSampleRingWeighted, 0, sizeof(version), &version);
    ok |= m_impl->api.pfnSetKernelArg(m_impl->kSampleRingWeighted, 1, sizeof(seed64), &seed64);
    ok |= m_impl->api.pfnSetKernelArg(m_impl->kSampleRingWeighted, 2, sizeof(cl_mem), &dCenters);
    ok |= m_impl->api.pfnSetKernelArg(m_impl->kSampleRingWeighted, 3, sizeof(count), &count);
    ok |= m_impl->api.pfnSetKernelArg(m_impl->kSampleRingWeighted, 4, sizeof(cl_mem), &dKernel);
    ok |= m_impl->api.pfnSetKernelArg(m_impl->kSampleRingWeighted, 5, sizeof(k), &k);
    ok |= m_impl->api.pfnSetKernelArg(m_impl->kSampleRingWeighted, 6, sizeof(kk), &kk);
    ok |= m_impl->api.pfnSetKernelArg(m_impl->kSampleRingWeighted, 7, sizeof(cl_mem), &dWeights);
    ok |= m_impl->api.pfnSetKernelArg(m_impl->kSampleRingWeighted, 8, sizeof(weightStepBlocks), &weightStepBlocks);
    ok |= m_impl->api.pfnSetKernelArg(m_impl->kSampleRingWeighted, 9, sizeof(weightOriginGX), &weightOriginGX);
    ok |= m_impl->api.pfnSetKernelArg(m_impl->kSampleRingWeighted, 10, sizeof(weightOriginGZ), &weightOriginGZ);
    ok |= m_impl->api.pfnSetKernelArg(m_impl->kSampleRingWeighted, 11, sizeof(weightW), &weightW);
    ok |= m_impl->api.pfnSetKernelArg(m_impl->kSampleRingWeighted, 12, sizeof(weightH), &weightH);
    ok |= m_impl->api.pfnSetKernelArg(m_impl->kSampleRingWeighted, 13, sizeof(defaultWeightMilli), &defaultWeightMilli);
    ok |= m_impl->api.pfnSetKernelArg(m_impl->kSampleRingWeighted, 14, sizeof(cl_mem), &dOutBlocks);
    ok |= m_impl->api.pfnSetKernelArg(m_impl->kSampleRingWeighted, 15, sizeof(cl_mem), &dOutWsum);
    const size_t global = static_cast<size_t>(count);
    if (ok == CL_SUCCESS)
        ok = m_impl->api.pfnEnqueueNDRangeKernel(m_impl->queue, m_impl->kSampleRingWeighted, 1, nullptr,
                                                 &global, nullptr, 0, nullptr, nullptr);
    if (ok == CL_SUCCESS) {
        outBlocks.resize(static_cast<size_t>(count));
        outWsum.resize(static_cast<size_t>(count));
        ok = m_impl->api.pfnEnqueueReadBuffer(m_impl->queue, dOutBlocks, CL_TRUE, 0, outBytes,
                                              outBlocks.data(), 0, nullptr, nullptr);
        if (ok == CL_SUCCESS)
            ok = m_impl->api.pfnEnqueueReadBuffer(m_impl->queue, dOutWsum, CL_TRUE, 0, outBytes,
                                                  outWsum.data(), 0, nullptr, nullptr);
    }
    m_impl->api.pfnReleaseMemObject(dCenters);
    m_impl->api.pfnReleaseMemObject(dKernel);
    m_impl->api.pfnReleaseMemObject(dWeights);
    m_impl->api.pfnReleaseMemObject(dOutBlocks);
    m_impl->api.pfnReleaseMemObject(dOutWsum);
    if (ok != CL_SUCCESS) {
        outBlocks.clear();
        outWsum.clear();
        if (err) *err = std::string("GPU 加权采样执行失败: ") + clErrorText(ok);
        return false;
    }
    return true;
}

bool GpuSession::scanBedrockWords(int minX, int minZ, int w, int h,
                                  std::vector<uint64_t>& out, std::string* err)
{
    if (!m_ready || !m_impl) {
        m_lastError = "GPU 会话未就绪";
        if (err) *err = m_lastError;
        return false;
    }
    if (!m_impl->kBedrockWords) {
        m_lastError = "基岩打包字内核不可用";
        if (err) *err = m_lastError;
        return false;
    }
    if (w <= 0 || h <= 0) {
        m_lastError = "非法扫描尺寸";
        if (err) *err = m_lastError;
        return false;
    }
    const int wpr = (w + 63) / 64;
    const size_t words = static_cast<size_t>(wpr) * static_cast<size_t>(h);
    const size_t bytes = words * sizeof(cl_ulong);
    std::lock_guard<std::mutex> lock(m_impl->mu);
    if (!ensureOutBuffer(bytes, err)) return false;

    cl_kernel k = m_impl->kBedrockWords;
    cl_int rc = CL_SUCCESS;
    const auto setArg = [&](cl_uint idx, size_t sz, const void* v) {
        rc = m_impl->api.pfnSetKernelArg(k, idx, sz, v);
        return rc == CL_SUCCESS;
    };
    if (!setArg(0, sizeof(minX), &minX)) goto fail;
    if (!setArg(1, sizeof(minZ), &minZ)) goto fail;
    if (!setArg(2, sizeof(w), &w)) goto fail;
    if (!setArg(3, sizeof(h), &h)) goto fail;
    if (!setArg(4, sizeof(wpr), &wpr)) goto fail;
    if (!setArg(5, sizeof(cl_mem), &m_impl->outBuf)) goto fail;
    {
        size_t global = words;
        const size_t local = wordsLocalSize();
        rc = m_impl->api.pfnEnqueueNDRangeKernel(m_impl->queue, k, 1, nullptr, &global,
                                                 (local > 0 && global % local == 0) ? &local : nullptr,
                                                 0, nullptr, nullptr);
        if (rc != CL_SUCCESS) goto fail;
        out.resize(words);
        rc = m_impl->api.pfnEnqueueReadBuffer(m_impl->queue, m_impl->outBuf, CL_TRUE, 0, bytes,
                                              out.data(), 0, nullptr, nullptr);
        if (rc != CL_SUCCESS) goto fail;
    }
    return true;
fail:
    m_lastError = std::string("基岩打包字扫描失败: ") + clErrorText(rc);
    if (err) *err = m_lastError;
    return false;
}

bool GpuSession::scanBedrock(int minX, int minZ, int w, int h,
                             std::vector<uint8_t>& out, std::string* err)
{
    return runScan(1, 0, minX, minZ, w, h, out, err);
}

// =====================================================================================
// v3.19.0（strict-backend）：严格 GPU 自检
//
// 设计要点：
//   * 自检必须「真的在 GPU 上执行」并逐项与 CPU 参考对拍，而不是只做 clCreateKernel 成功检查；
//   * 扫描/图案/topK 的参考实现仍用独立的教科书式 Java LCG / 完整 MT19937（不复用 GPU 内核
//     的批量/捷径代码）；仅 v3.19.x 的 biome_weights_grid 校验复用 core 的真实
//     BiomeMap::biomeAtY + spawnWeight（独立 CPU cubiomes 路径，同样不复用 GPU kernel 代码）；
//   * 全部 28 个内核都是「必需」：缺任一 → selfCheck 立即失败并在 err 中指出内核名
//     （含 v3.19.x 的 biome_weights_grid（还需 cl_khr_fp64）、fast_eval_positions，以及
//      v3.19.y strict-mf-local 的 multi_farm_micro_prefix_rows/_cols 与 multi_farm_local_search）；
//   * 失败后 available() 仍可为 true（诊断用），但 selfCheckPassed()==false，GUI 不注入；
//   * 只读 GPU 输出 + CPU 参考，不读写任何搜索范围相关状态；额外分配探针大小有界（≤64MiB）
//     且按 CL_DEVICE_MAX_MEM_ALLOC_SIZE 收缩，与搜索范围无关。
// =====================================================================================

namespace {

// ---------- 独立 CPU 参考：Java 版（java.util.Random 精确 32 位溢出 + 48 位 LCG） ----------
inline int32_t scI32(uint64_t v) noexcept
{
    return static_cast<int32_t>(static_cast<uint32_t>(v));
}

uint64_t scJavaRowBase(int64_t worldSeed, int32_t cz) noexcept
{
    const int32_t t3 = scI32(static_cast<uint64_t>(static_cast<int64_t>(cz) * static_cast<int64_t>(cz)));
    const int32_t t4 = scI32(static_cast<uint64_t>(static_cast<int64_t>(cz) * 389711LL));
    uint64_t b = static_cast<uint64_t>(worldSeed);
    b += static_cast<uint64_t>(static_cast<int64_t>(t3) * 4392871LL);
    b += static_cast<uint64_t>(static_cast<int64_t>(t4));
    return b;
}

uint64_t scJavaXTail(int32_t x) noexcept
{
    const uint64_t xu = static_cast<uint64_t>(static_cast<uint32_t>(x));
    const int32_t t1 = scI32(xu * xu * 4987142ULL);
    const int32_t t2 = scI32(xu * 5947611ULL);
    uint64_t s = static_cast<uint64_t>(static_cast<int64_t>(t1));
    s += static_cast<uint64_t>(static_cast<int64_t>(t2));
    return s;
}

bool scRefJavaSlime(int64_t worldSeed, int32_t cx, int32_t cz) noexcept
{
    uint64_t s = scJavaRowBase(worldSeed, cz) + scJavaXTail(cx);
    s ^= 987234911ULL;
    uint64_t state = (s ^ 0x5DEECE66DULL) & 0xFFFFFFFFFFFFULL;
    for (;;) {
        state = (state * 0x5DEECE66DULL + 0xBULL) & 0xFFFFFFFFFFFFULL;
        const int32_t bits = static_cast<int32_t>(state >> 17);
        const int32_t val = bits % 10;
        // Java nextInt(10) 拒绝条件：bits - val + 9 < 0（int32 回绕）。
        if (static_cast<uint32_t>(bits) - static_cast<uint32_t>(val) + 9u < 0x80000000u) return val == 0;
    }
}

// ---------- 独立 CPU 参考：基岩版（完整 MT19937 init 624 + twist 624 + 首次加扰） ----------
bool scRefBedrockSlime(int32_t cx, int32_t cz) noexcept
{
    uint32_t mt[624];
    mt[0] = (static_cast<uint32_t>(cx) * 0x1F1F1F1Fu) ^ static_cast<uint32_t>(cz);
    for (uint32_t i = 1; i < 624u; ++i) {
        mt[i] = 1812433253u * (mt[i - 1u] ^ (mt[i - 1u] >> 30u)) + i;
    }
    for (int i = 0; i < 624; ++i) {
        const uint32_t y =
            (mt[i] & 0x80000000u) | (mt[(i + 1) % 624] & 0x7FFFFFFFu);
        mt[i] = mt[(i + 397) % 624] ^ (y >> 1u) ^ ((y & 1u) ? 0x9908B0DFu : 0u);
    }
    uint32_t y = mt[0];
    y ^= y >> 11u;
    y ^= (y << 7u) & 0x9D2C5680u;
    y ^= (y << 15u) & 0xEFC60000u;
    y ^= y >> 18u;
    return (y % 10u) == 0u;
}

inline bool scRefSlime(bool bedrock, int64_t seed, int32_t x, int32_t z) noexcept
{
    return bedrock ? scRefBedrockSlime(x, z) : scRefJavaSlime(seed, x, z);
}

int scRefWindowCount(bool bedrock, int64_t seed, int ax, int az, int g) noexcept
{
    int cnt = 0;
    for (int dz = 0; dz < g; ++dz) {
        for (int dx = 0; dx < g; ++dx) {
            cnt += scRefSlime(bedrock, seed, ax + dx, az + dz) ? 1 : 0;
        }
    }
    return cnt;
}

inline uint64_t scRand(uint64_t& s) noexcept
{
    s ^= s >> 12;
    s ^= s << 25;
    s ^= s >> 27;
    return s * 2685821657736338717ULL;
}

inline int scFloorDiv16(int v) noexcept
{
    return (v >= 0) ? (v / 16) : -(((-v) + 15) / 16);
}

inline bool scHitLess(const GpuSession::WindowCountHit& a, const GpuSession::WindowCountHit& b) noexcept
{
    if (a.x != b.x) return a.x < b.x;
    if (a.z != b.z) return a.z < b.z;
    return a.count < b.count;
}

void scSortHits(std::vector<GpuSession::WindowCountHit>& v)
{
    std::sort(v.begin(), v.end(), scHitLess);
}

bool scSameHits(std::vector<GpuSession::WindowCountHit> a, std::vector<GpuSession::WindowCountHit> b)
{
    scSortHits(a);
    scSortHits(b);
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].x != b[i].x || a[i].z != b[i].z || a[i].count != b[i].count) return false;
    }
    return true;
}

// 从 CPU 全量窗口计数里选一个阈值：使命中数约为 wantHits（便于在自检里比较非空命中集）。
int scPickThreshold(const std::vector<int>& counts, int wantHits) noexcept
{
    if (counts.empty()) return 1;
    std::vector<int> s = counts;
    std::sort(s.begin(), s.end(), [](int a, int b) { return a > b; });
    const int want = (std::max)(1, wantHits);
    const int idx = (std::min)(static_cast<int>(s.size()), want) - 1;
    return (std::max)(1, s[static_cast<size_t>(idx)]);
}

struct SelfCheckLog {
    int passCount = 0;
    int failCount = 0;
    int skipCount = 0;
    std::string report;
    std::string firstError;

    void pass(const std::string& what)
    {
        ++passCount;
        report += "  [PASS] " + what + "\n";
    }
    bool fail(const std::string& what)
    {
        ++failCount;
        report += "  [FAIL] " + what + "\n";
        if (firstError.empty()) firstError = what;
        return false;
    }
    void skip(const std::string& what)
    {
        ++skipCount;
        report += "  [SKIP] " + what + "\n";
    }
    void info(const std::string& what) { report += "  " + what + "\n"; }
};

// ---------- 诊断/测试用的作用域环境变量守卫（只在本线程自检期间生效并恢复） ----------
class ScopedEnv {
public:
    ScopedEnv(const char* name, const char* value) : m_name(name)
    {
        const char* old = std::getenv(name);
        if (old != nullptr) {
            m_hadOld = true;
            m_old = old;
        }
#ifdef _WIN32
        _putenv_s(m_name.c_str(), value ? value : "");
#else
        if (value) setenv(name, value, 1); else unsetenv(name);
#endif
    }
    ~ScopedEnv()
    {
#ifdef _WIN32
        _putenv_s(m_name.c_str(), m_hadOld ? m_old.c_str() : "");
#else
        if (m_hadOld) setenv(m_name.c_str(), m_old.c_str(), 1); else unsetenv(m_name.c_str());
#endif
    }
    ScopedEnv(const ScopedEnv&) = delete;
    ScopedEnv& operator=(const ScopedEnv&) = delete;

private:
    std::string m_name;
    std::string m_old;
    bool m_hadOld = false;
};

// 仅当前线程的 H1 相位开关作用域守卫（自检结束后恢复；不触碰全局环境变量）。
class ScopedH1ThreadOverride {
public:
    explicit ScopedH1ThreadOverride(int mode)
        : m_prev(g_h1PhaseThreadOverride)
    {
        g_h1PhaseThreadOverride = (mode > 0) ? 1 : (mode < 0 ? -1 : 0);
    }
    ~ScopedH1ThreadOverride() { g_h1PhaseThreadOverride = m_prev; }
    ScopedH1ThreadOverride(const ScopedH1ThreadOverride&) = delete;
    ScopedH1ThreadOverride& operator=(const ScopedH1ThreadOverride&) = delete;

private:
    int m_prev;
};

// ---------- 自检条目：逐位扫描 ----------
bool scCheckByteScan(SelfCheckLog& log, GpuSession& gpu, bool bedrock, int64_t seed, int minX, int minZ,
                     int w, int h, const std::string& tag)
{
    std::vector<uint8_t> got;
    std::string e;
    const bool ok = bedrock ? gpu.scanBedrock(minX, minZ, w, h, got, &e)
                            : gpu.scanJava(seed, minX, minZ, w, h, got, &e);
    if (!ok) return log.fail(tag + " 字节扫描执行失败: " + (e.empty() ? "未知错误" : e));
    const size_t wantN = static_cast<size_t>(w) * static_cast<size_t>(h);
    if (got.size() != wantN) {
        return log.fail(tag + " 字节扫描输出尺寸 " + std::to_string(got.size()) + " != " + std::to_string(wantN));
    }
    size_t mism = 0;
    for (int z = 0; z < h; ++z) {
        for (int x = 0; x < w; ++x) {
            const bool want = scRefSlime(bedrock, seed, minX + x, minZ + z);
            if ((got[static_cast<size_t>(z) * static_cast<size_t>(w) + static_cast<size_t>(x)] != 0) != want) ++mism;
        }
    }
    if (mism != 0) {
        return log.fail(tag + " 字节扫描与 CPU 不一致: " + std::to_string(mism) + "/" + std::to_string(wantN));
    }
    log.pass(tag + " 字节扫描逐位一致（" + std::to_string(wantN) + " 区块, minX=" + std::to_string(minX) +
             ", minZ=" + std::to_string(minZ) + ", w=" + std::to_string(w) + ", h=" + std::to_string(h) + "）");
    return true;
}

bool scCheckWordScan(SelfCheckLog& log, GpuSession& gpu, bool bedrock, int64_t seed, int minX, int minZ,
                     int w, int h, const std::string& tag)
{
    std::vector<uint64_t> got;
    std::string e;
    const bool ok = bedrock ? gpu.scanBedrockWords(minX, minZ, w, h, got, &e)
                            : gpu.scanJavaWords(seed, minX, minZ, w, h, got, &e);
    if (!ok) return log.fail(tag + " 打包字扫描执行失败: " + (e.empty() ? "未知错误" : e));
    const int wpr = (w + 63) / 64;
    const size_t wantN = static_cast<size_t>(wpr) * static_cast<size_t>(h);
    if (got.size() != wantN) {
        return log.fail(tag + " 打包字扫描输出尺寸 " + std::to_string(got.size()) + " != " + std::to_string(wantN));
    }
    size_t mism = 0;
    for (int z = 0; z < h; ++z) {
        for (int x = 0; x < w; ++x) {
            const uint64_t word = got[static_cast<size_t>(z) * static_cast<size_t>(wpr) +
                                      static_cast<size_t>(x >> 6)];
            const bool gb = ((word >> static_cast<unsigned>(x & 63)) & 1ULL) != 0;
            const bool want = scRefSlime(bedrock, seed, minX + x, minZ + z);
            if (gb != want) ++mism;
        }
    }
    if (mism != 0) {
        return log.fail(tag + " 打包字扫描与 CPU 不一致: " + std::to_string(mism) + "/" +
                        std::to_string(static_cast<size_t>(w) * static_cast<size_t>(h)));
    }
    // 尾 word 中 x>=w 的位不参与判定（内核按公式算满 64 位，调用方按 w 掩码），这里只验证有效位。
    log.pass(tag + " 打包字扫描逐位一致（w=" + std::to_string(w) + ", wpr=" + std::to_string(wpr) + ", " +
             std::to_string(w * h) + " 区块，尾 word 仅比较 x<w 的有效位）");
    return true;
}

// ---------- 自检条目：相位复用打包字内核（scan_java_words_phase4/8/15） ----------
bool scCheckPhaseWords(SelfCheckLog& log, GpuSession& gpu, int64_t seed)
{
    // 原型路径由环境变量开关控制（默认关闭）；自检期间临时开启，结束即恢复。
    ScopedEnv phaseEnv("SLIME_GPU_PHASE_WORDS", "1");
    const int baseX = -75, baseZ = -5, tileW = 70, tileH = 3;
    const int wpr = (tileW + 63) / 64;
    const int64_t kP = 131072;
    const size_t planeWords = static_cast<size_t>(wpr) * static_cast<size_t>(tileH);
    for (int nBand : {4, 8, 15}) {
        std::vector<uint64_t> got;
        std::string e;
        if (!gpu.scanJavaWordsPhase(seed, baseX, baseZ, tileW, tileH, nBand, got, &e)) {
            return log.fail("scan_java_words_phase 扫描(nBand=" + std::to_string(nBand) + ") 执行失败: " +
                            (e.empty() ? "未知错误" : e));
        }
        const size_t wantWords = planeWords * static_cast<size_t>(2 * nBand);
        if (got.size() != wantWords) {
            return log.fail("scan_java_words_phase(nBand=" + std::to_string(nBand) + ") 输出字数 " +
                            std::to_string(got.size()) + " != " + std::to_string(wantWords));
        }
        size_t mism = 0, bits = 0;
        for (int k = 0; k < 2; ++k) {
            for (int b = 0; b < nBand; ++b) {
                const int plane = k * nBand + b;
                const int64_t ox0 = static_cast<int64_t>(baseX) + static_cast<int64_t>(k) * kP;
                const int64_t oz0 = static_cast<int64_t>(baseZ) + static_cast<int64_t>(b) * kP;
                for (int z = 0; z < tileH; ++z) {
                    for (int x = 0; x < tileW; ++x) {
                        const uint64_t word =
                            got[static_cast<size_t>(plane) * planeWords + static_cast<size_t>(z) * static_cast<size_t>(wpr) +
                                static_cast<size_t>(x >> 6)];
                        const bool gb = ((word >> static_cast<unsigned>(x & 63)) & 1ULL) != 0;
                        const bool want = scRefJavaSlime(
                            seed, static_cast<int32_t>(ox0 + x), static_cast<int32_t>(oz0 + z));
                        ++bits;
                        if (gb != want) ++mism;
                    }
                }
            }
        }
        if (mism != 0) {
            return log.fail("scan_java_words_phase(nBand=" + std::to_string(nBand) + ") 与 CPU 不一致: " +
                            std::to_string(mism) + "/" + std::to_string(bits));
        }
    }
    log.pass("scan_java_words_phase4/8/15：base=(-75,-5)、tile=70x3（非 64 对齐）、2 个 x 相位 × nBand 个 z 带，"
             "全部相位平面与 CPU 逐位一致（含 rare-rejection 修正）");
    return true;
}

// ---------- 自检条目：window_scores vs 暴力 CPU 参考 ----------
bool scCheckWindowScores(SelfCheckLog& log, GpuSession& gpu)
{
    constexpr int kRegionMinCX = -12;
    constexpr int kRegionMinCZ = -12;
    constexpr int kRegionW = 26;
    constexpr int kRegionH = 26;
    constexpr int kWpr = (kRegionW + 63) / 64;
    uint64_t rng = 0x9E3779B97F4A7C15ULL;
    std::vector<uint64_t> slimeWords(static_cast<size_t>(kWpr) * static_cast<size_t>(kRegionH), 0);
    for (int lz = 0; lz < kRegionH; ++lz) {
        for (int lx = 0; lx < kRegionW; ++lx) {
            if ((scRand(rng) % 10ULL) < 3ULL) {
                slimeWords[static_cast<size_t>(lz) * static_cast<size_t>(kWpr) + static_cast<size_t>(lx >> 6)] |=
                    1ULL << static_cast<unsigned>(lx & 63);
            }
        }
    }
    // 权重覆盖 0 / 负 / 正（内核语义：weight<=0 不计分）。
    std::vector<int64_t> weights(static_cast<size_t>(kRegionW) * static_cast<size_t>(kRegionH), 0);
    for (size_t i = 0; i < weights.size(); ++i) {
        const uint64_t r = scRand(rng);
        if ((r % 8ULL) == 0ULL) {
            weights[i] = 0;
        } else if ((r % 8ULL) == 1ULL) {
            weights[i] = -static_cast<int64_t>(1 + (r >> 8) % 5ULL);
        } else {
            weights[i] = static_cast<int64_t>(1 + (r >> 8) % 5ULL) * 1000000000LL;
        }
    }
    const int nxMin = -3, nxMax = 3, nzMin = -2, nzMax = 2, windowHalf = 128;
    std::vector<int64_t> got;
    std::string e;
    if (!gpu.windowScores(slimeWords.data(), kWpr, weights.data(), kRegionMinCX, kRegionMinCZ, kRegionW,
                          kRegionH, nxMin, nxMax, nzMin, nzMax, windowHalf, got, &e)) {
        return log.fail("window_scores 执行失败: " + (e.empty() ? "未知错误" : e));
    }
    const int nxCount = nxMax - nxMin + 1, nzCount = nzMax - nzMin + 1;
    if (got.size() != static_cast<size_t>(nxCount) * static_cast<size_t>(nzCount)) {
        return log.fail("window_scores 输出数量 " + std::to_string(got.size()) + " != " +
                        std::to_string(nxCount * nzCount));
    }
    size_t mism = 0;
    for (int iz = 0; iz < nzCount; ++iz) {
        for (int ix = 0; ix < nxCount; ++ix) {
            const int cx = (nxMin + ix) * 8; // 8 格点阵（方块坐标，可负）
            const int cz = (nzMin + iz) * 8;
            const int minX = cx - windowHalf, maxX = cx + windowHalf - 1;
            const int minZ = cz - windowHalf, maxZ = cz + windowHalf - 1;
            const int ccx0 = scFloorDiv16(minX), ccx1 = scFloorDiv16(maxX);
            const int ccz0 = scFloorDiv16(minZ), ccz1 = scFloorDiv16(maxZ);
            int64_t total = 0;
            for (int ccz = ccz0; ccz <= ccz1; ++ccz) {
                const int z0 = (std::max)(minZ, ccz * 16);
                const int z1 = (std::min)(maxZ, ccz * 16 + 15);
                const int lz = ccz - kRegionMinCZ;
                if (lz < 0 || lz >= kRegionH || z1 < z0) continue;
                for (int ccx = ccx0; ccx <= ccx1; ++ccx) {
                    const int lx = ccx - kRegionMinCX;
                    if (lx < 0 || lx >= kRegionW) continue;
                    const uint64_t word =
                        slimeWords[static_cast<size_t>(lz) * static_cast<size_t>(kWpr) + static_cast<size_t>(lx >> 6)];
                    if (((word >> static_cast<unsigned>(lx & 63)) & 1ULL) == 0ULL) continue;
                    const int64_t wgt = weights[static_cast<size_t>(lz) * static_cast<size_t>(kRegionW) +
                                                static_cast<size_t>(lx)];
                    if (wgt <= 0) continue;
                    const int x0 = (std::max)(minX, ccx * 16);
                    const int x1 = (std::min)(maxX, ccx * 16 + 15);
                    if (x1 < x0) continue;
                    total += static_cast<int64_t>(x1 - x0 + 1) * static_cast<int64_t>(z1 - z0 + 1) * wgt;
                }
            }
            const int64_t want = got[static_cast<size_t>(iz) * static_cast<size_t>(nxCount) + static_cast<size_t>(ix)];
            if (want != total) {
                ++mism;
                if (mism <= 3) {
                    log.info("window_scores 不一致: nx=" + std::to_string(nxMin + ix) + " nz=" +
                             std::to_string(nzMin + iz) + " gpu=" + std::to_string(want) + " cpu=" +
                             std::to_string(total));
                }
            }
        }
    }
    if (mism != 0) return log.fail("window_scores 与暴力 CPU 参考不一致: " + std::to_string(mism) + " 个候选");
    log.pass("window_scores：26x26 合成位图 × 正/零/负权重，8 格点阵 " + std::to_string(nxCount) + "x" +
             std::to_string(nzCount) + " 个候选（负原点、256x256 窗口、含 0/负权重）与暴力 CPU 全一致");
    return true;
}

// ---------- 自检条目：multi_farm_top_candidates vs CPU 排序（poolN=1/16/32） ----------
bool scCheckMultiFarmTopK(SelfCheckLog& log, GpuSession& gpu)
{
    const int nxMin = -4, nzMin = -3, nxCount = 14, nzCount = 12;
    const int tableCount = nxCount * nzCount;
    uint64_t rng = 0xD1B54A32D192ED03ULL;
    std::vector<int64_t> scores(static_cast<size_t>(tableCount));
    // 故意制造大量并列分（-3..5），验证 score DESC → nz ASC → nx ASC 的严格次序。
    for (int i = 0; i < tableCount; ++i) scores[static_cast<size_t>(i)] = static_cast<int64_t>(scRand(rng) % 9ULL) - 3;
    scores[0] = -1; // 真实候选分数 -1：仍必须排在 padding(-1,-1) 之前
    scores[tableCount - 1] = -1;

    const int32_t bounds[] = {
        -4, 9,  -3, 8,   // 全表
        0,  3,  0,  2,   // 4x3
        -2, 2,  -1, 3,   // 5x5（< poolN=32 → 需 padding）
        5,  5,  4,  4,   // 单候选
        -100, 100, -100, 100, // 越界：kernel 夹到全表
        20, 25, 20, 25,  // 完全在表外 → 全 padding
        3,  1,  0,  2,   // 反向边界 → 全 padding
        -4, 9,  5,  5,   // 单行（14 个）
        -4, -4, -3, 8,   // 单列（12 个）
        1,  2,  1,  2,   // 2x2
        -3, -2, -2, -1,  // 2x2，负原点区域
        -4, 9,  -3, 8,   // 全表重复位置（验证多位置）
    };
    const int positionCount = static_cast<int>(sizeof(bounds) / (4 * sizeof(int32_t)));
    const int poolNs[] = {1, 16, 32, 64};
    std::string summary;
    for (int poolN : poolNs) {
        std::vector<int64_t> gpuScores;
        std::vector<int32_t> gpuIdx;
        std::string e;
        if (!gpu.multiFarmTopK(scores.data(), nxMin, nzMin, nxCount, nzCount, bounds, positionCount, poolN,
                               gpuScores, gpuIdx, &e)) {
            return log.fail("multi_farm_top_candidates(poolN=" + std::to_string(poolN) + ") 执行失败: " +
                            (e.empty() ? "未知错误" : e));
        }
        const size_t wantTotal = static_cast<size_t>(positionCount) * static_cast<size_t>(poolN);
        if (gpuScores.size() != wantTotal || gpuIdx.size() != wantTotal) {
            return log.fail("multi_farm_top_candidates(poolN=" + std::to_string(poolN) + ") 输出规模 " +
                            std::to_string(gpuScores.size()) + "/" + std::to_string(gpuIdx.size()) + " != " +
                            std::to_string(wantTotal));
        }
        const int tableXMax = nxMin + nxCount - 1, tableZMax = nzMin + nzCount - 1;
        size_t mism = 0, realCand = 0, padded = 0;
        for (int p = 0; p < positionCount; ++p) {
            int loX = bounds[p * 4 + 0], hiX = bounds[p * 4 + 1];
            int loZ = bounds[p * 4 + 2], hiZ = bounds[p * 4 + 3];
            loX = (std::max)(loX, nxMin);
            hiX = (std::min)(hiX, tableXMax);
            loZ = (std::max)(loZ, nzMin);
            hiZ = (std::min)(hiZ, tableZMax);
            std::vector<int32_t> cand;
            if (loX <= hiX && loZ <= hiZ) {
                for (int nz = loZ; nz <= hiZ; ++nz) {
                    for (int nx = loX; nx <= hiX; ++nx) {
                        cand.push_back((nz - nzMin) * nxCount + (nx - nxMin));
                    }
                }
            }
            std::sort(cand.begin(), cand.end(), [&](int32_t a, int32_t b) {
                if (scores[static_cast<size_t>(a)] != scores[static_cast<size_t>(b)])
                    return scores[static_cast<size_t>(a)] > scores[static_cast<size_t>(b)];
                return a < b; // flat 升序 == nz 升序、nx 升序
            });
            realCand += cand.size();
            for (int r = 0; r < poolN; ++r) {
                int64_t wantScore = -1;
                int32_t wantIdx = -1;
                if (static_cast<size_t>(r) < cand.size()) {
                    wantIdx = cand[static_cast<size_t>(r)];
                    wantScore = scores[static_cast<size_t>(wantIdx)];
                } else {
                    ++padded;
                }
                const size_t at = static_cast<size_t>(p) * static_cast<size_t>(poolN) + static_cast<size_t>(r);
                if (gpuScores[at] != wantScore || gpuIdx[at] != wantIdx) {
                    ++mism;
                    if (mism <= 3) {
                        log.info("multiFarmTopK 不一致: poolN=" + std::to_string(poolN) + " p=" +
                                 std::to_string(p) + " r=" + std::to_string(r) + " gpu=(" +
                                 std::to_string(gpuScores[at]) + "," + std::to_string(gpuIdx[at]) + ") cpu=(" +
                                 std::to_string(wantScore) + "," + std::to_string(wantIdx) + ")");
                    }
                }
                // 候选边界：真实索引必须落在该位置 bounds（夹表后）内且可还原 nx/nz。
                if (gpuIdx[at] >= 0) {
                    const int gx = nxMin + (gpuIdx[at] % nxCount);
                    const int gz = nzMin + (gpuIdx[at] / nxCount);
                    if (gx < loX || gx > hiX || gz < loZ || gz > hiZ) ++mism;
                } else if (gpuScores[at] != -1) {
                    ++mism;
                }
            }
        }
        if (mism != 0) {
            return log.fail("multi_farm_top_candidates(poolN=" + std::to_string(poolN) + ") 与 CPU 排序不一致: " +
                            std::to_string(mism) + " 项");
        }
        if (!summary.empty()) summary += " / ";
        summary += "poolN=" + std::to_string(poolN) + "(" + std::to_string(realCand) + " 真实+" +
                   std::to_string(padded) + " padding)";
    }
    log.pass("multi_farm_top_candidates：4 组 poolN × 12 位置与 CPU 排序逐项一致；并列分/负原点/越界夹取/空边界/"
             "真实 -1 分与 padding 区分均覆盖 [" + summary + "]");
    return true;
}

// ---------- 自检条目：fast_eval_positions（快速档候选池 + 局域交换 + 并集评分） ----------
namespace {

int scFastFloorDiv(int a, int b)
{
    const int q = a / b;
    const int r = a % b;
    return (r != 0 && ((r < 0) != (b < 0))) ? q - 1 : q;
}

int scFastCeilDiv(int a, int b)
{
    return -scFastFloorDiv(-a, b);
}

// 与 MultiFarmFastPlanner.cpp 的 buildFastEvalSubcellPrefix 同公式（独立再实现做对拍）。
void scBuildSubcellPrefix(const std::vector<int64_t>& weights, int w, int h,
                          std::vector<int64_t>& out)
{
    const int pw = 2 * w;
    const int ph = 2 * h;
    const int stride = pw + 1;
    out.assign(static_cast<size_t>(ph + 1) * static_cast<size_t>(stride), 0);
    for (int z = 0; z < ph; ++z) {
        const int cz = z >> 1;
        int64_t acc = 0;
        int64_t* row = out.data() + static_cast<size_t>(z + 1) * static_cast<size_t>(stride);
        for (int x = 0; x < pw; ++x) {
            acc += 64LL * weights[static_cast<size_t>(cz) * static_cast<size_t>(w) +
                                  static_cast<size_t>(x >> 1)];
            row[x + 1] = acc;
        }
    }
    for (int z = 0; z < ph; ++z) {
        int64_t* cur = out.data() + static_cast<size_t>(z + 1) * static_cast<size_t>(stride);
        const int64_t* prev = out.data() + static_cast<size_t>(z) * static_cast<size_t>(stride);
        for (int x = 0; x <= pw; ++x) cur[x] += prev[x];
    }
}

struct ScFastCase {
    int centerX, centerZ, scatter, portalCount, candidateCap;
};

struct ScFastRef {
    bool valid = false;
    int64_t score = 0;
    std::vector<int> nx;
    std::vector<int> nz;
};

// 独立 CPU 参考：抽样候选排序（score DESC, nz ASC, nx ASC）→ 2 轮局域交换 →
// 子格前缀 + 容斥并集评分（与 kernel 设计同语义，但用 std::sort / 显式 mask 循环）。
ScFastRef scFastRefEval(const std::vector<int64_t>& scores, int scoreNxMin, int scoreNzMin,
                        int scoreNxCount, const std::vector<int64_t>& prefix, int prefBaseX,
                        int prefBaseZ, int prefW, int prefH, const ScFastCase& c)
{
    ScFastRef r;
    const int minX = c.centerX - c.scatter;
    const int maxX = c.centerX + c.scatter;
    const int minZ = c.centerZ - c.scatter;
    const int maxZ = c.centerZ + c.scatter;
    const int nMinX = scFastCeilDiv(minX, 8);
    const int nMaxX = scFastFloorDiv(maxX, 8);
    const int nMinZ = scFastCeilDiv(minZ, 8);
    const int nMaxZ = scFastFloorDiv(maxZ, 8);
    if (nMaxX < nMinX || nMaxZ < nMinZ) return r;
    const int nxCount = nMaxX - nMinX + 1;
    const int nzCount = nMaxZ - nMinZ + 1;
    const int64_t total = static_cast<int64_t>(nxCount) * nzCount;
    if (total < c.portalCount) return r;
    int stride = 1;
    if (c.candidateCap > 0 && total > c.candidateCap) {
        stride = static_cast<int>(std::floor(std::sqrt(static_cast<double>(total) /
                                                       static_cast<double>(c.candidateCap))));
        if (stride < 1) stride = 1;
        auto sampleCount = [&](int s) -> int64_t {
            return static_cast<int64_t>((nxCount - 1) / s + 1) *
                   static_cast<int64_t>((nzCount - 1) / s + 1);
        };
        while (stride > 1 && sampleCount(stride) < c.portalCount) --stride;
        if (sampleCount(stride) < c.portalCount) stride = 1;
    }
    const int snx = (nxCount - 1) / stride + 1;
    const int snz = (nzCount - 1) / stride + 1;
    const int64_t sampled = static_cast<int64_t>(snx) * snz;
    if (sampled < c.portalCount) return r;
    const int pick = static_cast<int>((std::min)(static_cast<int64_t>(c.portalCount), sampled));
    const int poolN = static_cast<int>((std::min)(
        sampled, static_cast<int64_t>((std::max)(pick + 8, pick * 4))));
    struct Cand {
        int nx, nz, fi;
        int64_t score;
    };
    std::vector<Cand> cands;
    cands.reserve(static_cast<size_t>(sampled));
    for (int iz = 0; iz < snz; ++iz) {
        for (int ix = 0; ix < snx; ++ix) {
            const int nz = nMinZ + iz * stride;
            const int nx = nMinX + ix * stride;
            Cand cc;
            cc.nx = nx;
            cc.nz = nz;
            cc.fi = iz * snx + ix;
            cc.score = scores[static_cast<size_t>((nz - scoreNzMin) * scoreNxCount +
                                                  (nx - scoreNxMin))];
            cands.push_back(cc);
        }
    }
    std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) {
        if (a.score != b.score) return a.score > b.score;
        return a.fi < b.fi;
    });
    cands.resize(static_cast<size_t>(poolN));
    const int pstride = prefW + 1;
    auto unionScore = [&](const std::vector<int>& sel) -> int64_t {
        int64_t score = 0;
        const int totalMask = 1 << pick;
        for (int mask = 1; mask < totalMask; ++mask) {
            int x0 = INT32_MIN / 2;
            int x1 = INT32_MAX / 2;
            int z0 = INT32_MIN / 2;
            int z1 = INT32_MAX / 2;
            int bits = 0;
            for (int i = 0; i < pick; ++i) {
                if (mask & (1 << i)) {
                    const Cand& cd = cands[static_cast<size_t>(sel[static_cast<size_t>(i)])];
                    x0 = (std::max)(x0, cd.nx - 16);
                    x1 = (std::min)(x1, cd.nx + 16);
                    z0 = (std::max)(z0, cd.nz - 16);
                    z1 = (std::min)(z1, cd.nz + 16);
                    ++bits;
                }
            }
            if (x0 >= x1 || z0 >= z1) continue;
            const int lx0 = x0 - prefBaseX;
            const int lx1 = x1 - prefBaseX;
            const int lz0 = z0 - prefBaseZ;
            const int lz1 = z1 - prefBaseZ;
            if (lx0 < 0 || lz0 < 0 || lx1 > prefW || lz1 > prefH) continue;
            const int64_t s =
                prefix[static_cast<size_t>(lz1) * static_cast<size_t>(pstride) + lx1] -
                prefix[static_cast<size_t>(lz0) * static_cast<size_t>(pstride) + lx1] -
                prefix[static_cast<size_t>(lz1) * static_cast<size_t>(pstride) + lx0] +
                prefix[static_cast<size_t>(lz0) * static_cast<size_t>(pstride) + lx0];
            if (bits & 1) score += s;
            else score -= s;
        }
        return score;
    };
    std::vector<int> sel(static_cast<size_t>(pick));
    for (int i = 0; i < pick; ++i) sel[static_cast<size_t>(i)] = i;
    int64_t best = unionScore(sel);
    for (int pass = 0; pass < 2; ++pass) {
        bool improved = false;
        for (int si = 0; si < pick && !improved; ++si) {
            for (int ci = 0; ci < poolN; ++ci) {
                bool in = false;
                for (int i = 0; i < pick; ++i) {
                    if (sel[static_cast<size_t>(i)] == ci) {
                        in = true;
                        break;
                    }
                }
                if (in) continue;
                std::vector<int> trial = sel;
                trial[static_cast<size_t>(si)] = ci;
                const int64_t v = unionScore(trial);
                if (v > best) {
                    best = v;
                    sel.swap(trial);
                    improved = true;
                    break;
                }
            }
        }
        if (!improved) break;
    }
    r.valid = true;
    r.score = best;
    for (int i = 0; i < pick; ++i) {
        const Cand& cd = cands[static_cast<size_t>(sel[static_cast<size_t>(i)])];
        r.nx.push_back(cd.nx);
        r.nz.push_back(cd.nz);
    }
    return r;
}

bool scFastGeom(const ScFastCase& c, slime::FastEvalMeta& m)
{
    m = slime::FastEvalMeta{};
    const int nMinX = scFastCeilDiv(c.centerX - c.scatter, 8);
    const int nMaxX = scFastFloorDiv(c.centerX + c.scatter, 8);
    const int nMinZ = scFastCeilDiv(c.centerZ - c.scatter, 8);
    const int nMaxZ = scFastFloorDiv(c.centerZ + c.scatter, 8);
    if (nMaxX < nMinX || nMaxZ < nMinZ) return false;
    const int nxCount = nMaxX - nMinX + 1;
    const int nzCount = nMaxZ - nMinZ + 1;
    const int64_t total = static_cast<int64_t>(nxCount) * nzCount;
    if (total < c.portalCount) return false;
    int stride = 1;
    if (c.candidateCap > 0 && total > c.candidateCap) {
        stride = static_cast<int>(std::floor(std::sqrt(static_cast<double>(total) /
                                                       static_cast<double>(c.candidateCap))));
        if (stride < 1) stride = 1;
        auto sampleCount = [&](int s) -> int64_t {
            return static_cast<int64_t>((nxCount - 1) / s + 1) *
                   static_cast<int64_t>((nzCount - 1) / s + 1);
        };
        while (stride > 1 && sampleCount(stride) < c.portalCount) --stride;
        if (sampleCount(stride) < c.portalCount) stride = 1;
    }
    const int64_t sampled = static_cast<int64_t>((nxCount - 1) / stride + 1) *
                            static_cast<int64_t>((nzCount - 1) / stride + 1);
    if (sampled < c.portalCount) return false;
    const int pick = static_cast<int>((std::min)(static_cast<int64_t>(c.portalCount), sampled));
    m.nMinX = nMinX;
    m.nMaxX = nMaxX;
    m.nMinZ = nMinZ;
    m.nMaxZ = nMaxZ;
    m.stride = stride;
    m.pick = pick;
    m.poolN = static_cast<int>((std::min)(
        sampled, static_cast<int64_t>((std::max)(pick + 8, pick * 4))));
    return true;
}

} // namespace

bool scCheckFastEval(SelfCheckLog& log, GpuSession& gpu)
{
    // 合成权重网格（已按 slime 清零的 chunk 权重，1e9 定点；负原点）与共享子格前缀。
    const int gMinCX = -30;
    const int gMinCZ = -28;
    const int gw = 60;
    const int gh = 56;
    uint64_t rng = 0xF45E7E7A12345678ULL;
    std::vector<int64_t> weights(static_cast<size_t>(gw) * static_cast<size_t>(gh), 0);
    for (size_t i = 0; i < weights.size(); ++i) {
        const uint64_t r = scRand(rng);
        weights[i] = ((r % 100ULL) < 55ULL) ? 0
                                             : static_cast<int64_t>(scRand(rng) % 3000000000ULL);
    }
    std::vector<int64_t> sharedPrefix;
    scBuildSubcellPrefix(weights, gw, gh, sharedPrefix);

    // 得分表：故意制造大量并列（-4..8）与少量大分，覆盖 tie 顺序与 int64 数值。
    const int sNxMin = -20;
    const int sNzMin = -20;
    const int sNxCount = 41;
    const int sNzCount = 41;
    std::vector<int64_t> scores(static_cast<size_t>(sNxCount) * static_cast<size_t>(sNzCount));
    for (int iz = 0; iz < sNzCount; ++iz) {
        for (int ix = 0; ix < sNxCount; ++ix) {
            const uint64_t r = scRand(rng);
            int64_t v = static_cast<int64_t>(r % 13ULL) - 4;
            if ((r % 37ULL) == 0ULL) v = static_cast<int64_t>(scRand(rng) % 1000000ULL);
            scores[static_cast<size_t>(iz) * sNxCount + ix] = v;
        }
    }

    const ScFastCase cases[] = {
        { 0,  0,  64, 4, 1024 },  // 主场景：stride=1, poolN=16
        { 24, -16, 64, 4, 1024 }, // 平移（非零/负原点）
        { -40, 32, 80, 4, 1024 }, // 更大候选矩形
        { 8, -8, 48, 8, 1024 },   // K=8 → poolN=32
        { 0,  0,  64, 1, 1024 },  // K=1
        { -24, 8, 64, 2, 64 },    // stride>1, cap=64
        { 16, 16, 32, 8, 20 },    // stride=2, poolN=25
        { 0,  0,  64, 4, 16 },    // stride=4
        { -8, -8, 24, 4, 1024 },  // 小 scatter
        { 0,  0,  8, 16, 1024 },  // 无效：候选 9 < K=16（pick=0）
    };
    const int caseCount = static_cast<int>(sizeof(cases) / sizeof(cases[0]));
    const int positionCount = caseCount;
    const int pickStride = 16;
    size_t checked = 0;

    // ---- A) 共享前缀模式（全局栅格模式语义：所有位置共享同一张表/同一份前缀） ----
    {
        std::vector<slime::FastEvalMeta> metas(static_cast<size_t>(positionCount));
        for (int i = 0; i < positionCount; ++i) {
            const bool ok = scFastGeom(cases[i], metas[static_cast<size_t>(i)]);
            slime::FastEvalMeta& m = metas[static_cast<size_t>(i)];
            if (!ok) {
                m = slime::FastEvalMeta{};
                m.pick = 0;
                m.stride = 1;
                continue;
            }
            m.scoreOff = 0;
            m.scoreNxMin = sNxMin;
            m.scoreNzMin = sNzMin;
            m.scoreNxCount = sNxCount;
            m.prefOff = 0;
            m.prefBaseX = 2 * gMinCX;
            m.prefBaseZ = 2 * gMinCZ;
            m.prefW = 2 * gw;
            m.prefH = 2 * gh;
        }
        slime::FastEvalRequest req;
        req.meta = metas.data();
        req.positionCount = positionCount;
        req.pickStride = pickStride;
        req.scores = scores.data();
        req.scoreCount = static_cast<int64_t>(scores.size());
        req.prefix = sharedPrefix.data();
        req.prefixCount = static_cast<int64_t>(sharedPrefix.size());
        req.sharedPrefix = true;
        std::vector<int64_t> outScores;
        std::vector<int32_t> outPicks;
        std::vector<int32_t> outValid;
        std::string e;
        if (!gpu.fastEvalPositions(req, outScores, outPicks, outValid, &e)) {
            return log.fail("fast_eval_positions（共享前缀）执行失败: " +
                            (e.empty() ? std::string("未知错误") : e));
        }
        if (outScores.size() != static_cast<size_t>(positionCount) ||
            outValid.size() != static_cast<size_t>(positionCount) ||
            outPicks.size() != static_cast<size_t>(positionCount) * pickStride * 2) {
            return log.fail("fast_eval_positions（共享前缀）输出规模不符");
        }
        for (int i = 0; i < positionCount; ++i) {
            const ScFastRef ref = scFastRefEval(scores, sNxMin, sNzMin, sNxCount, sharedPrefix,
                                                2 * gMinCX, 2 * gMinCZ, 2 * gw, 2 * gh, cases[i]);
            const size_t at = static_cast<size_t>(i);
            if ((outValid[at] != 0) != ref.valid) {
                return log.fail("fast_eval_positions（共享前缀）valid 不一致: case " +
                                std::to_string(i) + " gpu=" + std::to_string(outValid[at]) +
                                " cpu=" + std::to_string(ref.valid ? 1 : 0));
            }
            if (!ref.valid) continue;
            if (outScores[at] != ref.score) {
                return log.fail("fast_eval_positions（共享前缀）得分不一致: case " +
                                std::to_string(i) + " gpu=" + std::to_string(outScores[at]) +
                                " cpu=" + std::to_string(ref.score));
            }
            const int pick = static_cast<int>(ref.nx.size());
            for (int j = 0; j < pick; ++j) {
                const size_t po = (at * static_cast<size_t>(pickStride) +
                                   static_cast<size_t>(j)) * 2;
                if (outPicks[po] != ref.nx[static_cast<size_t>(j)] ||
                    outPicks[po + 1] != ref.nz[static_cast<size_t>(j)]) {
                    return log.fail("fast_eval_positions（共享前缀）picks 不一致: case " +
                                    std::to_string(i) + " slot " + std::to_string(j) +
                                    " gpu=(" + std::to_string(outPicks[po]) + "," +
                                    std::to_string(outPicks[po + 1]) + ") cpu=(" +
                                    std::to_string(ref.nx[static_cast<size_t>(j)]) + "," +
                                    std::to_string(ref.nz[static_cast<size_t>(j)]) + ")");
                }
            }
            ++checked;
        }
    }

    // ---- B) 逐位置前缀模式（局部/全图模式语义：每个位置独立权重子网格 + 前缀） ----
    {
        std::vector<slime::FastEvalMeta> metas(static_cast<size_t>(positionCount));
        std::vector<int64_t> prefixAll;
        std::vector<std::vector<int64_t>> perPrefix(static_cast<size_t>(positionCount));
        std::vector<std::vector<int64_t>> perWeights(static_cast<size_t>(positionCount));
        for (int i = 0; i < positionCount; ++i) {
            const ScFastCase& c = cases[i];
            slime::FastEvalMeta& m = metas[static_cast<size_t>(i)];
            const bool ok = scFastGeom(c, m);
            if (!ok) {
                m = slime::FastEvalMeta{};
                m.pick = 0;
                m.stride = 1;
                continue;
            }
            const int minCX = scFastFloorDiv(c.centerX - c.scatter - 128, 16);
            const int maxCX = scFastFloorDiv(c.centerX + c.scatter + 127, 16);
            const int minCZ = scFastFloorDiv(c.centerZ - c.scatter - 128, 16);
            const int maxCZ = scFastFloorDiv(c.centerZ + c.scatter + 127, 16);
            const int w = maxCX - minCX + 1;
            const int h = maxCZ - minCZ + 1;
            std::vector<int64_t>& pw = perWeights[static_cast<size_t>(i)];
            pw.assign(static_cast<size_t>(w) * static_cast<size_t>(h), 0);
            for (int lz = 0; lz < h; ++lz) {
                for (int lx = 0; lx < w; ++lx) {
                    const int gx = minCX + lx - gMinCX;
                    const int gz = minCZ + lz - gMinCZ;
                    if (gx < 0 || gz < 0 || gx >= gw || gz >= gh) {
                        return log.fail("fast_eval_positions 自检几何越出合成权重网格");
                    }
                    pw[static_cast<size_t>(lz) * static_cast<size_t>(w) +
                       static_cast<size_t>(lx)] =
                        weights[static_cast<size_t>(gz) * static_cast<size_t>(gw) +
                                static_cast<size_t>(gx)];
                }
            }
            scBuildSubcellPrefix(pw, w, h, perPrefix[static_cast<size_t>(i)]);
            m.scoreOff = 0;
            m.scoreNxMin = sNxMin;
            m.scoreNzMin = sNzMin;
            m.scoreNxCount = sNxCount;
            m.prefOff = static_cast<int32_t>(prefixAll.size());
            m.prefBaseX = 2 * minCX;
            m.prefBaseZ = 2 * minCZ;
            m.prefW = 2 * w;
            m.prefH = 2 * h;
            prefixAll.insert(prefixAll.end(), perPrefix[static_cast<size_t>(i)].begin(),
                             perPrefix[static_cast<size_t>(i)].end());
        }
        slime::FastEvalRequest req;
        req.meta = metas.data();
        req.positionCount = positionCount;
        req.pickStride = pickStride;
        req.scores = scores.data();
        req.scoreCount = static_cast<int64_t>(scores.size());
        req.prefix = prefixAll.data();
        req.prefixCount = static_cast<int64_t>(prefixAll.size());
        req.sharedPrefix = false;
        std::vector<int64_t> outScores;
        std::vector<int32_t> outPicks;
        std::vector<int32_t> outValid;
        std::string e;
        if (!gpu.fastEvalPositions(req, outScores, outPicks, outValid, &e)) {
            return log.fail("fast_eval_positions（逐位置前缀）执行失败: " +
                            (e.empty() ? std::string("未知错误") : e));
        }
        for (int i = 0; i < positionCount; ++i) {
            if (metas[static_cast<size_t>(i)].pick <= 0) continue;
            const ScFastCase& c = cases[i];
            const int minCX = scFastFloorDiv(c.centerX - c.scatter - 128, 16);
            const int minCZ = scFastFloorDiv(c.centerZ - c.scatter - 128, 16);
            const int w = metas[static_cast<size_t>(i)].prefW / 2;
            const int h = metas[static_cast<size_t>(i)].prefH / 2;
            const ScFastRef ref =
                scFastRefEval(scores, sNxMin, sNzMin, sNxCount, perPrefix[static_cast<size_t>(i)],
                              2 * minCX, 2 * minCZ, 2 * w, 2 * h, c);
            const size_t at = static_cast<size_t>(i);
            if ((outValid[at] != 0) != ref.valid || outScores[at] != ref.score) {
                return log.fail("fast_eval_positions（逐位置前缀）结果不一致: case " +
                                std::to_string(i) + " gpu score=" +
                                std::to_string(outScores[at]) + " cpu=" +
                                std::to_string(ref.score) + " valid=" +
                                std::to_string(outValid[at]));
            }
            for (size_t j = 0; j < ref.nx.size(); ++j) {
                const size_t po = (at * static_cast<size_t>(pickStride) + j) * 2;
                if (outPicks[po] != ref.nx[j] || outPicks[po + 1] != ref.nz[j]) {
                    return log.fail("fast_eval_positions（逐位置前缀）picks 不一致: case " +
                                    std::to_string(i) + " slot " + std::to_string(j));
                }
            }
            ++checked;
        }
    }

    log.pass("fast_eval_positions：共享前缀 + 逐位置前缀 2 种模式 × " +
             std::to_string(caseCount) + " 组位置（K=1/2/4/8、stride=1/2/4、poolN=16/25/32、"
             "并列分/负原点/invalid）与 CPU 参考（候选排序+2 轮交换+容斥并集）逐项一致；共 " +
             std::to_string(checked) + " 个有效位置");
    return true;
}

// ---------- 自检条目：multi_farm_local_search vs CPU 贪心局域交换 + 掩码 OR 并集 ----------
// v3.19.y（strict-mf-local）：覆盖 K<=8（旧容斥范围）与 K>8（旧 mask OR 范围）以及
// 旧 top-K 上限 32 与新上限 64；权重含 0/负值，史莱姆位图含稀疏/全 1（并列分）两种。
bool scCheckMultiFarmLocalSearch(SelfCheckLog& log, GpuSession& gpu)
{
    const int regionMinCX = -20, regionMinCZ = -20;
    const int regionW = 40, regionH = 40;
    const int wpr = (regionW + 63) / 64;
    const int nxMin = -4, nzMin = -4, nxCount = 9, nzCount = 9;
    const int positionCount = 4;
    const int32_t bounds[] = {
        -4, 4, -4, 4,   // 81 candidates
        -4, 4, -4, 4,   // 81
        -4, 3, -4, 3,   // 64
        -3, 4, -3, 4,   // 64
    };
    struct LocalCase { int pick; int poolN; };
    const LocalCase cases[] = {
        {1, 16}, {2, 16}, {8, 32}, {10, 40}, {12, 48}, {16, 64},
    };
    size_t totalChecked = 0;
    for (int variant = 0; variant < 2; ++variant) {
        const bool uniform = (variant == 1);
        std::vector<uint64_t> words(static_cast<size_t>(wpr) * regionH, ~0ULL);
        std::vector<int64_t> weights(static_cast<size_t>(regionW) * regionH, 0);
        uint64_t rng = (uniform ? 0xA5A5F00D12345679ULL : 0x9E3779B97F4A7C15ULL) ^
                       static_cast<uint64_t>(variant);
        for (int lz = 0; lz < regionH; ++lz) {
            for (int lx = 0; lx < regionW; ++lx) {
                if (!uniform) {
                    // ~50% slime, pattern mixed so windows differ and overlap nontrivially
                    const bool s = ((scRand(rng) >> 9) & 1ULL) != 0ULL;
                    const size_t at = static_cast<size_t>(lz) * wpr + static_cast<size_t>(lx >> 6);
                    if (!s) words[at] &= ~(1ULL << (lx & 63));
                }
                static const int64_t wvals[] = {0, 500000000LL, 1000000000LL, 2500000000LL,
                                                -1000000000LL};
                weights[static_cast<size_t>(lz) * regionW + lx] =
                    uniform ? 1000000000LL
                            : wvals[static_cast<size_t>(scRand(rng) % 5ULL)];
            }
        }
        std::vector<int64_t> table;
        std::string e;
        if (!gpu.windowScores(words.data(), wpr, weights.data(), regionMinCX, regionMinCZ, regionW,
                              regionH, nxMin, nxMin + nxCount - 1, nzMin, nzMin + nzCount - 1, 128,
                              table, &e)) {
            return log.fail("multi_farm_local_search: window_scores 前置失败: " +
                            (e.empty() ? std::string("未知") : e));
        }
        // CPU 参考并集（独立于 GPU 扫描线算法）：按窗口块掩码 OR + popcount × 权重。
        const int cbMin = -10, cbN = 20;
        std::vector<uint64_t> um(static_cast<size_t>(cbN * cbN * 4), 0ULL);
        const auto fd = [](int a, int b) {
            const int q = a / b;
            const int r = a % b;
            return (r != 0 && ((r < 0) != (b < 0))) ? q - 1 : q;
        };
        const auto refUnion = [&](const int* slots, int pick, const int* poolFlat) -> int64_t {
            std::fill(um.begin(), um.end(), 0ULL);
            for (int i = 0; i < pick; ++i) {
                const int32_t f = poolFlat[slots[i]];
                const int nx = nxMin + f % nxCount;
                const int nz = nzMin + f / nxCount;
                const int minX = nx * 8 - 128, maxX = nx * 8 + 127;
                const int minZ = nz * 8 - 128, maxZ = nz * 8 + 127;
                for (int ccz = fd(minZ, 16); ccz <= fd(maxZ, 16); ++ccz) {
                    for (int ccx = fd(minX, 16); ccx <= fd(maxX, 16); ++ccx) {
                        const int x0 = (std::max)(minX, ccx * 16);
                        const int x1 = (std::min)(maxX, ccx * 16 + 15);
                        const int z0 = (std::max)(minZ, ccz * 16);
                        const int z1 = (std::min)(maxZ, ccz * 16 + 15);
                        if (x1 < x0 || z1 < z0) continue;
                        if (ccx < cbMin || ccx >= cbMin + cbN || ccz < cbMin ||
                            ccz >= cbMin + cbN)
                            continue;
                        const size_t base = (static_cast<size_t>(ccz - cbMin) * cbN +
                                             static_cast<size_t>(ccx - cbMin)) * 4;
                        const int lx0 = x0 - ccx * 16;
                        const int lx1 = x1 - ccx * 16;
                        const uint64_t row = ((~0ULL) >> (63 - (lx1 - lx0))) << lx0;
                        for (int z = z0; z <= z1; ++z) {
                            const int lz = z - ccz * 16;
                            um[base + static_cast<size_t>(lz >> 2)] |=
                                row << ((lz & 3) * 16);
                        }
                    }
                }
            }
            int64_t total = 0;
            for (int ccz = cbMin; ccz < cbMin + cbN; ++ccz) {
                for (int ccx = cbMin; ccx < cbMin + cbN; ++ccx) {
                    const int lx = ccx - regionMinCX;
                    const int lz = ccz - regionMinCZ;
                    if (lx < 0 || lz < 0 || lx >= regionW || lz >= regionH) continue;
                    const uint64_t word = words[static_cast<size_t>(lz) * wpr +
                                                static_cast<size_t>(lx >> 6)];
                    if (((word >> (lx & 63)) & 1ULL) == 0ULL) continue;
                    const int64_t w = weights[static_cast<size_t>(lz) * regionW + lx];
                    if (w <= 0) continue;
                    const size_t base = (static_cast<size_t>(ccz - cbMin) * cbN +
                                         static_cast<size_t>(ccx - cbMin)) * 4;
                    int blocks = 0;
                    for (int k = 0; k < 4; ++k) blocks += std::popcount(um[base + k]);
                    total += static_cast<int64_t>(blocks) * w;
                }
            }
            return total;
        };

        // 直接单窗口对拍：pick=1 / poolN=1，每位置一个候选 → 只测微格前缀 + 并集矩形。
        {
            const int candCount = nxCount * nzCount;
            std::vector<int32_t> singleFlat(static_cast<size_t>(candCount));
            for (int i = 0; i < candCount; ++i) singleFlat[static_cast<size_t>(i)] = i;
            slime::MultiFarmLocalSearchRequest sreq;
            sreq.slimeWords = words.data();
            sreq.wpr = wpr;
            sreq.chunkWeights = weights.data();
            sreq.regionMinCX = regionMinCX;
            sreq.regionMinCZ = regionMinCZ;
            sreq.regionW = regionW;
            sreq.regionH = regionH;
            sreq.poolIndices = singleFlat.data();
            sreq.nxMin = nxMin;
            sreq.nzMin = nzMin;
            sreq.nxCount = nxCount;
            sreq.positionCount = candCount;
            sreq.pick = 1;
            sreq.poolN = 1;
            std::vector<int64_t> oneScores;
            std::vector<int32_t> onePicks;
            std::string oe;
            if (!gpu.multiFarmLocalSearch(sreq, oneScores, onePicks, &oe))
                return log.fail("multi_farm_local_search single-window 对拍执行失败: " +
                                (oe.empty() ? std::string("未知") : oe));
            size_t bad = 0;
            for (int i = 0; i < candCount; ++i) {
                const int slot = 0;
                const int64_t want = refUnion(&slot, 1, singleFlat.data() + i);
                if (oneScores[static_cast<size_t>(i)] != want) {
                    if (bad < 3) {
                        log.info("  single-window mismatch variant=" + std::to_string(variant) +
                                 " cand=" + std::to_string(i) + " nx=" +
                                 std::to_string(nxMin + i % nxCount) + " nz=" +
                                 std::to_string(nzMin + i / nxCount) + " gpu=" +
                                 std::to_string(oneScores[static_cast<size_t>(i)]) + " cpu=" +
                                 std::to_string(want) + " table=" +
                                 std::to_string(table[static_cast<size_t>(i)]));
                    }
                    ++bad;
                }
                if (bad == 0 && i == 0) {
                    // keep
                }
            }
            if (bad != 0)
                return log.fail("multi_farm_local_search single-window（微格前缀/矩形和）不一致: " +
                                std::to_string(bad) + "/" + std::to_string(candCount));
        }

        for (const LocalCase& lc : cases) {
            std::vector<int64_t> poolScores;
            std::vector<int32_t> poolFlat;
            if (!gpu.multiFarmTopK(table.data(), nxMin, nzMin, nxCount, nzCount, bounds,
                                   positionCount, lc.poolN, poolScores, poolFlat, &e)) {
                return log.fail("multi_farm_local_search: topK(poolN=" +
                                std::to_string(lc.poolN) + ") 前置失败: " +
                                (e.empty() ? std::string("未知") : e));
            }
            slime::MultiFarmLocalSearchRequest req;
            req.slimeWords = words.data();
            req.wpr = wpr;
            req.chunkWeights = weights.data();
            req.regionMinCX = regionMinCX;
            req.regionMinCZ = regionMinCZ;
            req.regionW = regionW;
            req.regionH = regionH;
            req.poolIndices = poolFlat.data();
            req.nxMin = nxMin;
            req.nzMin = nzMin;
            req.nxCount = nxCount;
            req.positionCount = positionCount;
            req.pick = lc.pick;
            req.poolN = lc.poolN;
            std::vector<int64_t> gotScores;
            std::vector<int32_t> gotPicks;
            if (!gpu.multiFarmLocalSearch(req, gotScores, gotPicks, &e)) {
                return log.fail("multi_farm_local_search(pick=" + std::to_string(lc.pick) +
                                ",poolN=" + std::to_string(lc.poolN) + ") 执行失败: " +
                                (e.empty() ? std::string("未知") : e));
            }
            const size_t wantScores = static_cast<size_t>(positionCount);
            const size_t wantPicks = static_cast<size_t>(positionCount) * lc.pick;
            if (gotScores.size() != wantScores || gotPicks.size() != wantPicks)
                return log.fail("multi_farm_local_search 输出规模错误: " +
                                std::to_string(gotScores.size()) + "/" +
                                std::to_string(gotPicks.size()));
            size_t mism = 0;
            for (int p = 0; p < positionCount; ++p) {
                const int* pool = poolFlat.data() + static_cast<size_t>(p) * lc.poolN;
                int sel[32];
                for (int i = 0; i < lc.pick; ++i) sel[i] = i;
                int64_t best = refUnion(sel, lc.pick, pool);
                const int64_t initBest = best;
                std::string trace;
                for (int pass = 0; pass < 2; ++pass) {
                    int improved = 0;
                    for (int si = 0; si < lc.pick && !improved; ++si) {
                        for (int ci = 0; ci < lc.poolN; ++ci) {
                            int used = 0;
                            for (int j = 0; j < lc.pick; ++j)
                                if (sel[j] == ci) { used = 1; break; }
                            if (used) continue;
                            const int old = sel[si];
                            sel[si] = ci;
                            const int64_t v = refUnion(sel, lc.pick, pool);
                            if (v > best) {
                                best = v;
                                improved = 1;
                                trace += " commit(pass=" + std::to_string(pass) +
                                         ",si=" + std::to_string(si) + ",ci=" +
                                         std::to_string(ci) + ",v=" + std::to_string(v) + ")";
                                break;
                            }
                            sel[si] = old;
                        }
                    }
                    if (!improved) break;
                }
                const int32_t* gp = gotPicks.data() + static_cast<size_t>(p) * lc.pick;
                // 1) 选中槽必须合法且互不相同；2) GPU 分数必须等于 CPU 掩码 OR 精确并集；
                // 3) GPU 选择/得分必须与 CPU 贪心逐项一致。
                bool pickOk = true;
                for (int i = 0; i < lc.pick; ++i) {
                    if (gp[i] < 0 || gp[i] >= lc.poolN) pickOk = false;
                    for (int j = 0; j < i; ++j)
                        if (gp[i] == gp[j]) pickOk = false;
                }
                if (!pickOk) {
                    ++mism;
                    continue;
                }
                const int64_t gotUnion = refUnion(gp, lc.pick, pool);
                bool badPicks = false;
                for (int i = 0; i < lc.pick; ++i)
                    if (gp[i] != sel[i]) badPicks = true;
                if ((badPicks || gotUnion != gotScores[p] || gotScores[p] != best) && mism == 0) {
                    std::string dbg = "  local-search mismatch: variant=" + std::to_string(variant) +
                                      " pick=" + std::to_string(lc.pick) + " poolN=" +
                                      std::to_string(lc.poolN) + " p=" + std::to_string(p) +
                                      " gpuScore=" + std::to_string(gotScores[p]) +
                                      " cpuBest=" + std::to_string(best) +
                                      " initBest=" + std::to_string(initBest) +
                                      " trace=[" + trace + "]" +
                                      " gpuUnionOfPicks=" + std::to_string(gotUnion) + " gpuPicks=[";
                    for (int i = 0; i < lc.pick; ++i)
                        dbg += (i ? "," : "") + std::to_string(gp[i]);
                    dbg += "] cpuPicks=[";
                    for (int i = 0; i < lc.pick; ++i)
                        dbg += (i ? "," : "") + std::to_string(sel[i]);
                    dbg += "] pool=[";
                    for (int i = 0; i < lc.poolN; ++i)
                        dbg += (i ? "," : "") + std::to_string(pool[i]);
                    dbg += "]";
                    log.info(dbg);
                }
                if (gotUnion != gotScores[p] || gotScores[p] != best) ++mism;
                for (int i = 0; i < lc.pick; ++i)
                    if (gp[i] != sel[i]) ++mism;
                ++totalChecked;
            }
            if (mism != 0)
                return log.fail("multi_farm_local_search(variant=" + std::to_string(variant) +
                                ",pick=" + std::to_string(lc.pick) + ",poolN=" +
                                std::to_string(lc.poolN) + ") 与 CPU 不一致: " +
                                std::to_string(mism) + " 项");
        }
    }
    log.pass("multi_farm_local_search：2 组网格（稀疏权重含 0/负值 + 全史莱姆并列分）× 6 组"
             " (pick,poolN)=1/16,2/16,8/32,10/40,12/48,16/64 × 4 位置，与 CPU 贪心（掩码 OR 精确并集）"
             "逐项一致（" + std::to_string(totalChecked) + " 个位置；另有 81 候选单窗口微格前缀对拍；" +
             "多趟交换/并列不换/K>8/poolN>32 均覆盖）");
    return true;
}

// ---------- 自检条目：sample_ring_scores（Java + Bedrock） ----------
bool scCheckSampleRing(SelfCheckLog& log, GpuSession& gpu, int64_t seed)
{
    const int32_t centers[] = {
        -131, -3,  -1, 0,  0, 0,  77, -55,  131070, -131073,  1000000, -1000000,
    };
    const int count = static_cast<int>(sizeof(centers) / (2 * sizeof(int32_t)));
    const int k = 2, kk = 5;
    const int32_t kernel[25] = {
        0, 1, -1, 2, 0,
        1, 2, 0, -2, 1,
        -1, 0, 3, 0, -1,
        2, 1, 0, 1, 2,
        0, -1, 1, 0, 1,
    };
    size_t totalChecked = 0;
    for (int ver = 0; ver < 2; ++ver) {
        const bool bedrock = ver != 0;
        std::vector<int32_t> got;
        std::string e;
        if (!gpu.sampleRingScores(bedrock, seed, centers, count, k, kk, kernel, got, &e)) {
            return log.fail(std::string("sample_ring_scores(") + (bedrock ? "Bedrock" : "Java") + ") 执行失败: " +
                            (e.empty() ? "未知错误" : e));
        }
        if (got.size() != static_cast<size_t>(count)) {
            return log.fail("sample_ring_scores 输出数量 " + std::to_string(got.size()) + " != " +
                            std::to_string(count));
        }
        size_t mism = 0;
        for (int i = 0; i < count; ++i) {
            const int32_t cx = centers[i * 2], cz = centers[i * 2 + 1];
            int32_t want = 0;
            for (int dj = -k; dj <= k; ++dj) {
                const int krow = (dj + k) * kk;
                for (int di = -k; di <= k; ++di) {
                    const int32_t w = kernel[krow + di + k];
                    if (w == 0) continue;
                    if (scRefSlime(bedrock, seed, cx + di, cz + dj)) want += w;
                }
            }
            ++totalChecked;
            if (got[static_cast<size_t>(i)] != want) ++mism;
        }
        if (mism != 0) {
            return log.fail(std::string("sample_ring_scores(") + (bedrock ? "Bedrock" : "Java") +
                            ") 与 CPU 不一致: " + std::to_string(mism) + "/" + std::to_string(count));
        }
    }
    log.pass("sample_ring_scores：Java + Bedrock × 6 个中心（含负坐标/跨 2^17 相位边界），5x5 环形权重（含 0/负权）与 CPU 全一致（" +
             std::to_string(totalChecked) + " 个分数）");
    return true;
}

// ---------- 自检条目：sample_ring_scores_weighted（Java + Bedrock；逐区块/粗网格权重） ----------
bool scCheckSampleRingWeighted(SelfCheckLog& log, GpuSession& gpu, int64_t seed)
{
    const int32_t centers[] = {
        -131, -3,  -1, 0,  0, 0,  77, -55,  131070, -131073,  1000000, -1000000,
    };
    const int count = static_cast<int>(sizeof(centers) / (2 * sizeof(int32_t)));
    const int k = 2, kk = 5;
    const int32_t kernel[25] = {
        0, 1, -1, 2, 0,
        1, 2, 0, -2, 1,
        -1, 0, 3, 0, -1,
        2, 1, 0, 1, 2,
        0, -1, 1, 0, 1,
    };
    struct GridCase {
        int step, originGX, originGZ, w, h, defaultWeightMilli;
    };
    // step=13：非 16 对齐的粗网格（覆盖负原点 / 越界默认权重 / 边界）；
    // step=64：GUI rankingGridScale 的生产档位（1:64 群系网格，chunk→grid 向下取整）。
    const GridCase cases[] = {
        {13, -5, 7, 11, 9, 1000},
        {64, -40, 33, 12, 9, 1000},
    };
    const int32_t weightValues[] = {0, 250, 500, 1000, 1250, 2000, 4000};
    const auto floorDiv = [](int a, int b) {
        int q = a / b;
        const int r = a % b;
        if (r != 0 && ((r < 0) != (b < 0))) --q;
        return q;
    };
    size_t totalChecked = 0;
    for (const GridCase& gc : cases) {
        std::vector<int32_t> weights(static_cast<size_t>(gc.w) * static_cast<size_t>(gc.h), 0);
        uint64_t rng = 0x9E3779B97F4A7C15ULL ^ static_cast<uint64_t>(gc.step);
        for (size_t i = 0; i < weights.size(); ++i)
            weights[i] = weightValues[static_cast<size_t>(scRand(rng) % 7ULL)];
        for (int ver = 0; ver < 2; ++ver) {
            const bool bedrock = ver != 0;
            std::vector<int32_t> gotBlocks, gotWsum;
            std::string e;
            if (!gpu.sampleRingScoresWeighted(bedrock, seed, centers, count, k, kk, kernel, weights.data(),
                                              gc.step, gc.originGX, gc.originGZ, gc.w, gc.h,
                                              gc.defaultWeightMilli, gotBlocks, gotWsum, &e)) {
                return log.fail(std::string("sample_ring_scores_weighted(") +
                                (bedrock ? "Bedrock" : "Java") + ") 执行失败: " +
                                (e.empty() ? "未知错误" : e));
            }
            if (gotBlocks.size() != static_cast<size_t>(count) ||
                gotWsum.size() != static_cast<size_t>(count)) {
                return log.fail("sample_ring_scores_weighted 输出数量不符: blocks=" +
                                std::to_string(gotBlocks.size()) + " wsum=" +
                                std::to_string(gotWsum.size()) + " != " + std::to_string(count));
            }
            size_t mismBlocks = 0, mismWsum = 0;
            for (int i = 0; i < count; ++i) {
                const int32_t cx = centers[i * 2], cz = centers[i * 2 + 1];
                int32_t wantBlocks = 0, wantWsum = 0;
                for (int dj = -k; dj <= k; ++dj) {
                    const int krow = (dj + k) * kk;
                    const int z = cz + dj;
                    for (int di = -k; di <= k; ++di) {
                        const int32_t w = kernel[krow + di + k];
                        if (w == 0) continue;
                        const int x = cx + di;
                        if (!scRefSlime(bedrock, seed, x, z)) continue;
                        wantBlocks += w;
                        const int gx = floorDiv(x * 16 + 8, gc.step) - gc.originGX;
                        const int gz = floorDiv(z * 16 + 8, gc.step) - gc.originGZ;
                        const int32_t wm = (gx >= 0 && gz >= 0 && gx < gc.w && gz < gc.h)
                                               ? weights[static_cast<size_t>(gz) * gc.w + gx]
                                               : gc.defaultWeightMilli;
                        wantWsum += w * wm;
                    }
                }
                ++totalChecked;
                if (gotBlocks[static_cast<size_t>(i)] != wantBlocks) ++mismBlocks;
                if (gotWsum[static_cast<size_t>(i)] != wantWsum) ++mismWsum;
            }
            if (mismBlocks != 0 || mismWsum != 0) {
                return log.fail(std::string("sample_ring_scores_weighted(") +
                                (bedrock ? "Bedrock" : "Java") + ", step=" + std::to_string(gc.step) +
                                ") 与 CPU 不一致: blocks " + std::to_string(mismBlocks) + "/" +
                                std::to_string(count) + ", wsum " + std::to_string(mismWsum) + "/" +
                                std::to_string(count));
            }
        }
    }
    log.pass("sample_ring_scores_weighted：Java + Bedrock × 6 个中心 × 2 组权重网格（step=13/64，含负原点、"
             "越界默认权重、0/4000 权重、0/负核权）与 CPU 逐值一致（" + std::to_string(totalChecked) +
             " 个块数+加权分）");
    return true;
}

// ---------- 自检条目：annulus_cov（前缀表 → 环带覆盖） ----------
bool scCheckAnnulus(SelfCheckLog& log, GpuSession& gpu)
{
    const int w = 23, h = 17;
    uint64_t rng = 0xA24BAED4963EE407ULL;
    std::vector<int> occ(static_cast<size_t>(w) * static_cast<size_t>(h), 0);
    for (size_t i = 0; i < occ.size(); ++i) occ[i] = static_cast<int>(scRand(rng) % 4ULL);
    // 2D 前缀和：(w+1)*(h+1)，行跨度 w+1（与 kernel 索引一致）。
    std::vector<int> pref(static_cast<size_t>(w + 1) * static_cast<size_t>(h + 1), 0);
    for (int z = 0; z < h; ++z) {
        for (int x = 0; x < w; ++x) {
            pref[static_cast<size_t>(z + 1) * static_cast<size_t>(w + 1) + static_cast<size_t>(x + 1)] =
                occ[static_cast<size_t>(z) * static_cast<size_t>(w) + static_cast<size_t>(x)] +
                pref[static_cast<size_t>(z) * static_cast<size_t>(w + 1) + static_cast<size_t>(x + 1)] +
                pref[static_cast<size_t>(z + 1) * static_cast<size_t>(w + 1) + static_cast<size_t>(x)] -
                pref[static_cast<size_t>(z) * static_cast<size_t>(w + 1) + static_cast<size_t>(x)];
        }
    }
    struct Case {
        int originX, originZ, step, nx, nz, firstX, firstZ, innerRadius, outerRadius;
    };
    const Case cases[] = {
        {-37, 22, 5, 7, 6, -100, -80, 6, 13},
        {-3, -11, 1, 5, 4, -52, -40, 0, 20},
    };
    for (const Case& c : cases) {
        std::vector<int> got;
        std::string e;
        if (!gpu.annulusCoverage(pref.data(), w, h, c.originX, c.originZ, c.step, c.nx, c.nz, c.firstX,
                                 c.firstZ, c.innerRadius, c.outerRadius, got, &e)) {
            return log.fail("annulus_cov 执行失败: " + (e.empty() ? "未知错误" : e));
        }
        if (got.size() != static_cast<size_t>(c.nx) * static_cast<size_t>(c.nz)) {
            return log.fail("annulus_cov 输出数量 " + std::to_string(got.size()) + " != " +
                            std::to_string(c.nx * c.nz));
        }
        size_t mism = 0;
        for (int iz = 0; iz < c.nz; ++iz) {
            for (int ix = 0; ix < c.nx; ++ix) {
                const int cx = c.firstX + ix * c.step;
                const int cz = c.firstZ + iz * c.step;
                int total = 0;
                for (int dz = -c.outerRadius; dz <= c.outerRadius; ++dz) {
                    for (int dx = -c.outerRadius; dx <= c.outerRadius; ++dx) {
                        if (dx * dx + dz * dz > c.outerRadius * c.outerRadius) continue;
                        const int lx = cx + dx - c.originX, lz = cz + dz - c.originZ;
                        if (lx < 0 || lx >= w || lz < 0 || lz >= h) continue;
                        total += occ[static_cast<size_t>(lz) * static_cast<size_t>(w) + static_cast<size_t>(lx)];
                    }
                }
                if (c.innerRadius > 0) {
                    const int r2 = c.innerRadius * c.innerRadius - 1; // 与 kernel 相同：减去 d2 <= rIn^2-1
                    for (int dz = -c.innerRadius; dz <= c.innerRadius; ++dz) {
                        for (int dx = -c.innerRadius; dx <= c.innerRadius; ++dx) {
                            if (dx * dx + dz * dz > r2) continue;
                            const int lx = cx + dx - c.originX, lz = cz + dz - c.originZ;
                            if (lx < 0 || lx >= w || lz < 0 || lz >= h) continue;
                            total -= occ[static_cast<size_t>(lz) * static_cast<size_t>(w) + static_cast<size_t>(lx)];
                        }
                    }
                }
                const int want = got[static_cast<size_t>(iz) * static_cast<size_t>(c.nx) + static_cast<size_t>(ix)];
                if (want != total) ++mism;
            }
        }
        if (mism != 0) {
            return log.fail("annulus_cov 与 CPU 环带计数不一致: " + std::to_string(mism) + "/" +
                            std::to_string(c.nx * c.nz) + "（rIn=" + std::to_string(c.innerRadius) +
                            ", rOut=" + std::to_string(c.outerRadius) + "）");
        }
    }
    log.pass("annulus_cov：23x17 随机占用图 × 2 组环带参数（含负原点、越界裁剪、rIn=0/6、rOut=13/20）与 CPU 暴力环带计数全一致");
    return true;
}

// ---------- 自检条目：pattern_stream（Java + Bedrock；计数模式 + 命中列表模式） ----------
bool scCheckPatternStream(SelfCheckLog& log, GpuSession& gpu, int64_t seed)
{
    const int rows = 2, cols = 3;
    const int axMin = -24, axMax = -5, azMin = -9, azMax = 5;
    const int w = axMax - axMin + cols, h = azMax - azMin + rows;
    // 图案 A：1 个绿格 + 5 个白格（约 6% 命中）；图案 B：全白（约 53% 命中，覆盖多命中/块预留）。
    const uint32_t enableMasks[2][2] = { {0x7u, 0x7u}, {0x7u, 0x7u} };
    const uint32_t greenMasks[2][2] = { {0x1u, 0x0u}, {0x0u, 0x0u} };
    std::string detail;
    for (int ver = 0; ver < 2; ++ver) {
        const bool bedrock = ver != 0;
        for (int pi = 0; pi < 2; ++pi) {
            std::vector<GpuSession::WindowCountHit> cpuHits;
            for (int z = azMin; z <= azMax; ++z) {
                for (int x = axMin; x <= axMax; ++x) {
                    bool match = true;
                    for (int dz = 0; dz < rows && match; ++dz) {
                        for (int cc = 0; cc < cols; ++cc) {
                            if (((enableMasks[pi][dz] >> cc) & 1u) == 0u) continue;
                            const bool green = ((greenMasks[pi][dz] >> cc) & 1u) != 0u;
                            if (scRefSlime(bedrock, seed, x + cc, z + dz) != green) {
                                match = false;
                                break;
                            }
                        }
                    }
                    if (match) {
                        GpuSession::WindowCountHit hit;
                        hit.x = x;
                        hit.z = z;
                        hit.count = 1;
                        cpuHits.push_back(hit);
                    }
                }
            }
            std::atomic<bool> cancel{false};
            std::string e;
            // 1) count-only（maxHits=0）：只校验总数，不写命中。
            {
                std::vector<GpuSession::WindowCountHit> hits;
                uint32_t total = 0;
                bool truncated = false;
                if (!gpu.patternStream(seed, bedrock, rows, cols, w, h, axMin, axMax, azMin, azMax,
                                       enableMasks[pi], greenMasks[pi], 0, cancel, hits, &e, &truncated, &total)) {
                    return log.fail("pattern_stream计数模式执行失败: " + (e.empty() ? "未知错误" : e));
                }
                if (total != cpuHits.size() || !hits.empty()) {
                    return log.fail("pattern_stream 计数模式与 CPU 不一致: gpu total=" + std::to_string(total) +
                                    " cpu=" + std::to_string(cpuHits.size()) + " hits.size=" +
                                    std::to_string(hits.size()));
                }
            }
            // 2) 命中列表模式（maxHits 足够大，不应 truncated）。
            {
                std::vector<GpuSession::WindowCountHit> hits;
                uint32_t total = 0;
                bool truncated = false;
                if (!gpu.patternStream(seed, bedrock, rows, cols, w, h, axMin, axMax, azMin, azMax,
                                       enableMasks[pi], greenMasks[pi], 4096, cancel, hits, &e, &truncated,
                                       &total)) {
                    return log.fail("pattern_stream 命中列表模式执行失败: " + (e.empty() ? "未知错误" : e));
                }
                if (total != cpuHits.size() || truncated || !scSameHits(hits, cpuHits)) {
                    return log.fail("pattern_stream 命中列表与 CPU 不一致: gpu total=" + std::to_string(total) +
                                    " hits=" + std::to_string(hits.size()) + " cpu=" +
                                    std::to_string(cpuHits.size()) + " truncated=" +
                                    std::to_string(truncated ? 1 : 0));
                }
            }
            if (!detail.empty()) detail += " / ";
            detail += std::string(bedrock ? "Bedrock" : "Java") + (pi == 0 ? " A" : " B") + "=" +
                      std::to_string(cpuHits.size());
        }
    }
    log.pass("pattern_stream：Java/Bedrock × 2 图案 ×（计数模式 + 命中列表模式）与 CPU 逐命中一致；负原点 20x15 锚点，"
             "包括全白高命中图案 [" + detail + "]");
    return true;
}

// ---------- 自检条目：density_stream / density_stream_h1 窗口计数 ----------
bool scCheckWindowCounts(SelfCheckLog& log, GpuSession& gpu, bool bedrock, int64_t seed, int g,
                         const char* kernelLabel)
{
    const int w = 40, h = 40;
    const int axMin = -19, azMin = -11;
    const int axMax = axMin + w - g, azMax = azMin + h - g;
    std::vector<int> counts;
    counts.reserve(static_cast<size_t>(axMax - axMin + 1) * static_cast<size_t>(azMax - azMin + 1));
    for (int az = azMin; az <= azMax; ++az) {
        for (int ax = axMin; ax <= axMax; ++ax) {
            counts.push_back(scRefWindowCount(bedrock, seed, ax, az, g));
        }
    }
    const int thr = scPickThreshold(counts, 8);
    std::vector<GpuSession::WindowCountHit> cpuHits;
    for (int az = azMin; az <= azMax; ++az) {
        for (int ax = axMin; ax <= axMax; ++ax) {
            const int cnt = scRefWindowCount(bedrock, seed, ax, az, g);
            if (cnt >= thr) {
                GpuSession::WindowCountHit hit;
                hit.x = ax;
                hit.z = az;
                hit.count = static_cast<unsigned char>((std::min)(cnt, 255));
                cpuHits.push_back(hit);
            }
        }
    }
    std::vector<GpuSession::WindowCountHit> hits;
    std::string e;
    uint32_t total = 0;
    bool truncated = false;
    std::atomic<bool> cancel{false};
    if (!gpu.scanWindowCounts(seed, bedrock, g, thr, w, h, axMin, axMax, azMin, azMax, 4096, 0, 0, cancel,
                              hits, &e, &total, false, 0, 0, &truncated)) {
        return log.fail(std::string(kernelLabel) + " 窗口计数执行失败: " + (e.empty() ? "未知错误" : e));
    }
    if (total != cpuHits.size() || truncated || !scSameHits(hits, cpuHits)) {
        return log.fail(std::string(kernelLabel) + " 窗口计数与 CPU 不一致: gpu total=" + std::to_string(total) +
                        " hits=" + std::to_string(hits.size()) + " cpu=" + std::to_string(cpuHits.size()) +
                        " truncated=" + std::to_string(truncated ? 1 : 0));
    }
    log.pass(std::string(kernelLabel) + " 窗口计数：" + (bedrock ? "Bedrock" : "Java") + " g=" + std::to_string(g) +
             "、40x40 区域、阈值 " + std::to_string(thr) + " → " + std::to_string(cpuHits.size()) +
             " 个命中 (x,z,count) 与 CPU 全量逐位一致");
    return true;
}

// ---------- 自检条目：H1 相位内核（fill1/stage1、fill15/stage15） ----------
bool scCheckH1Phase(SelfCheckLog& log, GpuSession& gpu, int64_t seed)
{
    // 仅当前线程；让相位自检不依赖 SLIME_RING_H1_PHASE 环境变量。
    ScopedH1ThreadOverride overrideGuard(1);

    for (int nBand : {1, 15}) {
        GpuSession::H1PhaseParams p{};
        p.worldSeed = seed;
        p.baseX = -3;
        p.baseZ = 2;
        p.groupsX = 1;
        p.groupsZ = 1;
        p.nBand = nBand;
        if (nBand == 1) {
            p.axMin = -3;
            p.axMax = 131069 + 8; // 覆盖 x 相位 0 的全部锚点 + 相位 1 的前 9 个锚点
            p.azMin = 2;
            p.azMax = 7;
        } else {
            p.axMin = -3;
            p.axMax = 5;
            p.azMin = 2;
            p.azMax = 7;
        }
        p.maxHits = 4096;
        p.mode = 0;
        p.bucketShift = 0;
        p.start2x = 0;
        p.start2z = 0;
        p.cutoffD2 = 0;

        std::vector<std::pair<int, int>> anchors;
        std::vector<int> counts;
        for (int k = 0; k < 2; ++k) {
            for (int b = 0; b < nBand; ++b) {
                const int ox0 = p.baseX + k * 131072;
                const int oz0 = p.baseZ + b * 131072;
                const int xLo = (std::max)(ox0, p.axMin), xHi = (std::min)(ox0 + 255, p.axMax);
                const int zLo = (std::max)(oz0, p.azMin), zHi = (std::min)(oz0 + 255, p.azMax);
                for (int z = zLo; z <= zHi; ++z) {
                    for (int x = xLo; x <= xHi; ++x) {
                        anchors.emplace_back(x, z);
                        counts.push_back(scRefWindowCount(false, seed, x, z, 15));
                    }
                }
            }
        }
        if (anchors.empty()) return log.fail("H1 相位自检夹具未覆盖任何锚点");
        const int thr = scPickThreshold(counts, 8);
        p.thr = thr;
        std::vector<GpuSession::WindowCountHit> cpuHits;
        for (size_t i = 0; i < anchors.size(); ++i) {
            if (counts[i] >= thr) {
                GpuSession::WindowCountHit hit;
                hit.x = anchors[i].first;
                hit.z = anchors[i].second;
                hit.count = static_cast<unsigned char>((std::min)(counts[i], 255));
                cpuHits.push_back(hit);
            }
        }
        std::vector<GpuSession::WindowCountHit> hits;
        std::vector<uint32_t> bitmap;
        uint32_t total = 0;
        std::string e;
        const bool wantBitmap = (nBand == 1);
        if (!gpu.h1PhaseGroups(p, hits, &total, &e, wantBitmap ? &bitmap : nullptr)) {
            return log.fail("H1 相位 h1PhaseGroups(nBand=" + std::to_string(nBand) + ") 执行失败: " +
                            (e.empty() ? "未知错误" : e));
        }
        if (total != cpuHits.size() || !scSameHits(hits, cpuHits)) {
            return log.fail("H1 相位 h1PhaseGroups(nBand=" + std::to_string(nBand) + ") 命中与 CPU 不一致: gpu total=" +
                            std::to_string(total) + " hits=" + std::to_string(hits.size()) + " cpu=" +
                            std::to_string(cpuHits.size()));
        }
        if (wantBitmap) {
            // 逐字对拍 bitmap（fill1 的直接输出；272 列有效、末 word 低 16 位，270 行；2 个 x 相位平面）。
            const size_t planeWords = 2430;
            size_t mism = 0, checked = 0;
            for (int k = 0; k < 2; ++k) {
                for (int b = 0; b < nBand; ++b) {
                    const int plane = k * nBand + b;
                    const int ox0 = p.baseX + k * 131072;
                    const int oz0 = p.baseZ + b * 131072;
                    for (int row = 0; row < 270; ++row) {
                        for (int word = 0; word < 9; ++word) {
                            uint32_t exp = 0;
                            for (int bit = 0; bit < 32; ++bit) {
                                const int ox = word * 32 + bit;
                                if (ox < 272 && scRefJavaSlime(seed, ox0 + ox, oz0 + row)) exp |= 1u << bit;
                            }
                            const size_t idx = static_cast<size_t>(plane) * planeWords +
                                               static_cast<size_t>(row) * 9 + static_cast<size_t>(word);
                            ++checked;
                            if (idx >= bitmap.size() || bitmap[idx] != exp) ++mism;
                        }
                    }
                }
            }
            if (mism != 0 || checked != bitmap.size()) {
                return log.fail("H1 相位 fill1 bitmap 与 CPU 不一致: " + std::to_string(mism) + "/" +
                                std::to_string(checked) + " 字（bitmap.size=" + std::to_string(bitmap.size()) + "）");
            }
        }
        log.pass("H1 相位 nBand=" + std::to_string(nBand) + "：fill" + std::to_string(nBand) + "+stage" +
                 std::to_string(nBand) + " 在阈值 " + std::to_string(thr) + " 下 " + std::to_string(cpuHits.size()) +
                 " 个命中与 CPU 15x15 参考全一致" +
                 (wantBitmap ? "；bitmap 4860 字（2 平面 x 270 行 x 9 字，272 列）逐位一致" : ""));
    }
    return true;
}

// ---------- 自检条目：H1 相位生产路径（packed fillc15+stagec15；小区域 + 临时放宽覆盖效率门禁） ----------
bool scCheckH1PhaseScanCounts(SelfCheckLog& log, GpuSession& gpu, int64_t seed)
{
    ScopedH1ThreadOverride overrideGuard(1);
    // 生产门禁默认要求 2P×15P 大区域（≥0.5），小自检夹具会被拒；这里临时放宽到 0 以在
    // 小区域上真实执行 packed fillc15/stagec15 + rare 修正 + 距离直方图，随后立即恢复。
    ScopedEnv minEffGuard("SLIME_H1_PHASE_MIN_EFF", "0");

    const int g = 15;
    const int axMin = -3, axMax = 5, azMin = 2, azMax = 7;
    const int w = axMax - axMin + g, h = azMax - azMin + g;
    std::vector<int> counts;
    for (int az = azMin; az <= azMax; ++az) {
        for (int ax = axMin; ax <= axMax; ++ax) counts.push_back(scRefWindowCount(false, seed, ax, az, g));
    }
    const int thr = scPickThreshold(counts, 4);
    std::vector<GpuSession::WindowCountHit> cpuHits;
    for (int az = azMin; az <= azMax; ++az) {
        for (int ax = axMin; ax <= axMax; ++ax) {
            const int cnt = scRefWindowCount(false, seed, ax, az, g);
            if (cnt >= thr) {
                GpuSession::WindowCountHit hit;
                hit.x = ax;
                hit.z = az;
                hit.count = static_cast<unsigned char>((std::min)(cnt, 255));
                cpuHits.push_back(hit);
            }
        }
    }
    const int64_t start2x = 2LL * axMin + (g - 1);
    const int64_t start2z = 2LL * azMin + (g - 1);
    std::atomic<bool> cancel{false};
    GpuSession::H1PhaseScanResult res;
    std::string e;
    if (!gpu.h1PhaseScanCounts(seed, axMin, axMax, azMin, azMax, thr, 4096, 0, start2x, start2z, 0, cancel,
                               res, &e)) {
        return log.fail("H1 相位 h1PhaseScanCounts 执行失败: " + (e.empty() ? "未知错误" : e));
    }
    if (res.total != cpuHits.size() || res.truncated || !scSameHits(res.hits, cpuHits)) {
        return log.fail("H1 相位 h1PhaseScanCounts 命中与 CPU 不一致: gpu total=" + std::to_string(res.total) +
                        " hits=" + std::to_string(res.hits.size()) + " cpu=" + std::to_string(cpuHits.size()) +
                        " truncated=" + std::to_string(res.truncated ? 1 : 0));
    }
    // 距离直方图（mode=0）与 CPU 同一分桶口径逐桶对拍。
    int64_t maxD2 = (2LL * w) * (2LL * w) + (2LL * h) * (2LL * h);
    int expShift = 0;
    while ((maxD2 >> expShift) > 1023 && expShift < 40) ++expShift;
    uint32_t expHist[1024] = {};
    for (const auto& hit : cpuHits) {
        const int64_t off2x = 2LL * hit.x + (g - 1) - start2x;
        const int64_t off2z = 2LL * hit.z + (g - 1) - start2z;
        const int64_t d2 = off2x * off2x + off2z * off2z;
        int64_t bucket = d2 >> expShift;
        if (bucket > 1023) bucket = 1023;
        ++expHist[bucket];
    }
    size_t histMism = 0;
    if (res.bucketShift != expShift) ++histMism;
    for (int b = 0; b < 1024; ++b) {
        if (res.hist[b] != expHist[b]) ++histMism;
    }
    if (histMism != 0) {
        return log.fail("H1 相位 h1PhaseScanCounts 直方图与 CPU 不一致: " + std::to_string(histMism) +
                        " 桶 （bucketShift gpu=" + std::to_string(res.bucketShift) + " cpu=" +
                        std::to_string(expShift) + "）");
    }
    const char* pf = std::getenv("SLIME_H1_PACKED_FILL");
    const bool packed = !(pf != nullptr && std::atoi(pf) == 0);
    if (packed) {
        log.pass("H1 相位生产路径（packed fillc15+stagec15）：小区域 9x6 锚点、阈值 " + std::to_string(thr) + " → " +
                 std::to_string(cpuHits.size()) + " 个命中与 CPU 一致，1024 桶距离直方图（shift=" +
                 std::to_string(expShift) + "）逐桶一致");
    } else {
        log.pass("H1 相位生产路径（classic fill15+stage15；SLIME_H1_PACKED_FILL=0）：小区域 9x6 锚点、阈值 " +
                 std::to_string(thr) + " → " + std::to_string(cpuHits.size()) +
                 " 个命中与 CPU 一致，距离直方图逐桶一致");
        log.skip("H1 packed 变体（fillc15+stagec15）数值对拍：SLIME_H1_PACKED_FILL=0 已禁用（仅存在性检查）");
    }
    return true;
}

} // namespace

// ---------- v3.19.x（strict-biome）：GPU 群系权重 vs CPU BiomeMap+spawnWeight ----------
// Independent reference path: real slime::BiomeMap (cubiomes CPU, single-point
// biomeAtY) + slime::spawnWeight + the same llround(1e9) quantisation the
// planners use. Covers all 1.18+ biome-tree families, both weight platforms,
// default/large/single world types, scale 1 (voronoi) and scale 4, negative
// coordinates and multi-farm chunk centres.
bool scCheckBiomeWeights(SelfCheckLog& log, GpuSession& gpu)
{
    struct Fixture {
        const char* tag;
        const char* versionLabel;
        int64_t seed;
        int wgType;      // 0 default, 1 large, 2 single
        int singleId;
        int y;
        int scale;
        int originX, originZ;
        int w, h;
        int step;
        int platform;    // 0 Java, 1 Bedrock
    };
    const Fixture fixtures[] = {
        {"1.21.3 default scale4 Y=39", "1.21.3", 42, 0, 1, 39, 4, -514, -398, 17, 13, 4, 0},
        {"1.21.3 multi-farm Y=-63 scale1", "1.21.3", 42, 0, 1, -63, 1, -16 * 7 + 8, -16 * 5 + 8,
         13, 9, 16, 0},
        {"1.18.2 multi-farm negative seed", "1.18.2", -1234567890123456LL, 0, 1, -63, 1,
         16 * 1000 + 8, -16 * 1000 + 8, 7, 5, 16, 0},
        {"1.21.5 large_biomes scale4 Y=-55", "1.21.5", 987654321098765LL, 1, 1, -55, 4, -1000,
         968, 11, 7, 4, 0},
        {"26.3 default multi-farm", "26.3", 42, 0, 1, -63, 1, 16 * 3 + 8, -16 * 4 + 8, 6, 5, 16, 0},
        {"26.3 single_biome swamp", "26.3", 42, 2, 6, -63, 1, -16 * 2 + 8, 16 * 5 + 8, 5, 4, 16, 0},
        {"26.4 default multi-farm", "26.4", 42, 0, 1, -63, 1, 16 * 3 + 8, -16 * 4 + 8, 6, 5, 16, 0},
        {"26.4 single_biome ice_caves", "26.4", 42, 2, 189, -63, 1, -16 * 2 + 8, 16 * 5 + 8, 5, 4, 16, 0},
        {"1.21.3 Bedrock-weight multi-farm", "1.21.3", 42, 0, 1, -63, 1, 16 * 5 + 8,
         -16 * 6 + 8, 7, 5, 16, 1},
    };
    size_t totalSamples = 0;
    for (const Fixture& f : fixtures) {
        int versionId = -1;
        for (const auto& v : slime::javaVersionOptions())
            if (std::strcmp(v.label, f.versionLabel) == 0) versionId = v.id;
        if (versionId < 0) return log.fail(std::string("群系权重自检：未知版本标签 ") + f.versionLabel);

        slime::WorldGenOptions wg;
        wg.type = static_cast<slime::WorldGenType>(f.wgType);
        wg.singleBiomeId = f.singleId;
        slime::BiomeMap map;
        if (!map.init(versionId, f.seed, wg))
            return log.fail(std::string("群系权重自检：CPU BiomeMap.init 失败 (") + f.tag + ")");

        const size_t n = static_cast<size_t>(f.w) * static_cast<size_t>(f.h);
        std::vector<int64_t> want(n, 0);
        const slime::Platform platform =
            f.platform == 1 ? slime::Platform::Bedrock : slime::Platform::Java;
        for (int iz = 0; iz < f.h; ++iz) {
            for (int ix = 0; ix < f.w; ++ix) {
                const int bx = f.originX + ix * f.step;
                const int bz = f.originZ + iz * f.step;
                const int id = map.biomeAtY(bx, f.y, bz, f.scale);
                double w = id < 0 ? 0.0 : slime::spawnWeight(id, platform);
                if (!(w > 0.0) || !std::isfinite(w)) w = 0.0;
                want[static_cast<size_t>(iz) * f.w + static_cast<size_t>(ix)] =
                    static_cast<int64_t>(std::llround(w * 1000000000.0));
            }
        }
        slime::ChunkWeightRequest req;
        req.javaVersionId = versionId;
        req.seed = f.seed;
        req.worldGenType = f.wgType;
        req.singleBiomeId = f.singleId;
        req.weightY = f.y;
        req.scale = f.scale;
        req.originBlockX = f.originX;
        req.originBlockZ = f.originZ;
        req.w = f.w;
        req.h = f.h;
        req.stepX = f.step;
        req.stepZ = f.step;
        req.weightPlatform = f.platform;
        std::vector<int64_t> got;
        std::string e;
        if (!gpu.chunkWeights(req, got, &e))
            return log.fail(std::string("chunkWeights 执行失败 [") + f.tag + "]: " +
                            (e.empty() ? "未知错误" : e));
        if (got.size() != n)
            return log.fail(std::string("chunkWeights 输出数量不符 [") + f.tag + "]: " +
                            std::to_string(got.size()) + " != " + std::to_string(n));
        size_t mism = 0;
        for (size_t i = 0; i < n; ++i)
            if (got[i] != want[i]) ++mism;
        if (mism != 0) {
            size_t first = 0;
            while (first < n && got[first] == want[first]) ++first;
            return log.fail(std::string("chunkWeights 与 CPU 不一致 [") + f.tag + "]: " +
                            std::to_string(mism) + "/" + std::to_string(n) +
                            "，首个 @ix=" + std::to_string(first % f.w) + ",iz=" +
                            std::to_string(first / f.w) + " cpu=" + std::to_string(want[first]) +
                            " gpu=" + std::to_string(got[first]));
        }
        totalSamples += n;
    }
    const int fixtureCount = static_cast<int>(sizeof(fixtures) / sizeof(fixtures[0]));
    log.pass("biome_weights_grid：Java 1.18+ 群系权重 GPU 与 CPU BiomeMap+spawnWeight 逐位一致"
             "（" + std::to_string(fixtureCount) + " 组 × " + std::to_string(totalSamples) +
             " 样本；1.18.2/1.21.3/1.21.5/26.3/26.4；default/large/single；scale1 voronoi + scale4；"
             "Java+Bedrock 权重 LUT；负坐标/多农场 chunk 中心）");
    return true;
}

bool GpuSession::selfCheck(std::string* report, std::string* err)
{
    m_selfCheckPassed.store(false, std::memory_order_relaxed);
    SelfCheckLog log;
    const auto finish = [&]() -> bool {
        const bool ok = log.failCount == 0 && log.passCount > 0;
        std::string rep;
        rep += "===== SlimeFinder GPU 严格自检（v3.19.0）=====\n";
        rep += "设备: " + (m_device.name.empty() ? std::string("?") : m_device.name) + " | 类型: " +
               (m_device.isGpu ? "CL_DEVICE_TYPE_GPU（真实 GPU）" : "非 GPU") + " | 厂商: " +
               (m_device.vendor.empty() ? std::string("?") : m_device.vendor) + "\n";
        rep += "平台: " + (m_device.platformName.empty() ? std::string("?") : m_device.platformName) +
               " | OpenCL: " + (m_device.deviceVersion.empty() ? std::string("?") : m_device.deviceVersion) +
               " | 驱动: " + (m_device.driverVersion.empty() ? std::string("?") : m_device.driverVersion) + "\n";
        rep += "模块: " + (m_modulePath.empty() ? std::string("?") : m_modulePath) + "\n";
        char memBuf[160];
        std::snprintf(memBuf, sizeof(memBuf), "显存: %llu MB | 单次分配上限: %llu MB | 计算单元: %llu\n",
                      static_cast<unsigned long long>(m_device.globalMemBytes / (1024ULL * 1024ULL)),
                      static_cast<unsigned long long>(m_device.maxMemAllocBytes / (1024ULL * 1024ULL)),
                      static_cast<unsigned long long>(m_device.maxComputeUnits));
        rep += memBuf;
        rep += log.report;
        rep += "===== 结果: " + std::string(ok ? "PASS" : "FAIL") + "（通过 " + std::to_string(log.passCount) +
               " 项，失败 " + std::to_string(log.failCount) + " 项，跳过 " + std::to_string(log.skipCount) +
               " 项）=====\n";
        if (ok) {
            m_lastError.clear();
            if (err) err->clear();
        } else {
            const std::string why = log.firstError.empty() ? std::string("未知原因") : log.firstError;
            m_lastError = "GPU 严格自检失败：" + why;
            if (err) *err = m_lastError;
        }
        if (report) *report = std::move(rep);
        m_selfCheckPassed.store(ok, std::memory_order_relaxed);
        return ok;
    };
    try {
        if (!m_ready || m_impl == nullptr) {
            log.fail("GPU 会话未就绪（init 未成功），无法自检");
            return finish();
        }
        if (!m_device.isGpu || !isGpuDevice()) {
            log.fail("设备类型不是真实 CL_DEVICE_TYPE_GPU（拒绝 OpenCL CPU/加速器设备，不回退 CPU）");
            return finish();
        }
        log.pass("设备类型校验：所选设备为真实 CL_DEVICE_TYPE_GPU（非 CPU/加速器回退）");

        // v3.19.x（strict-biome）：GPU 群系权重需要 cl_khr_fp64（双精度 multi-noise）。
        if (m_device.extensions.find("cl_khr_fp64") == std::string::npos) {
            log.fail("设备不支持 cl_khr_fp64：无法运行 GPU 群系权重（加权 multi-farm 不能以严格 GPU 模式启动）");
        } else {
            log.pass("设备能力校验：支持 cl_khr_fp64（GPU 群系权重必需）");
        }
        // ---- 必需内核清单：全部 28 个；缺任一即失败并列出缺失内核名 ----
        // （v3.19.x：含 sample_ring_scores_weighted、biome_weights_grid 与 fast_eval_positions；
        //   v3.19.y strict-mf-local：含 multi_farm_micro_prefix_rows/_cols 与 multi_farm_local_search）
        struct KernelReq {
            const char* name;
            cl_kernel handle;
        };
        const KernelReq kernels[] = {
            {"scan_java_slime", m_impl->kJava},
            {"scan_java_words", m_impl->kJavaWords},
            {"scan_java_words_phase4", m_impl->kJavaWordsPhase4},
            {"scan_java_words_phase8", m_impl->kJavaWordsPhase8},
            {"scan_java_words_phase15", m_impl->kJavaWordsPhase15},
            {"scan_bedrock_slime", m_impl->kBedrock},
            {"scan_bedrock_words", m_impl->kBedrockWords},
            {"annulus_cov", m_impl->kAnnulus},
            {"density_stream", m_impl->kDensityStream},
            {"density_stream_h1", m_impl->kDensityStreamH1},
            {"dens_h1_phase_fill1", m_impl->kH1PhaseFill1},
            {"dens_h1_phase_fill15", m_impl->kH1PhaseFill15},
            {"dens_h1_phase_stage1", m_impl->kH1PhaseStage1},
            {"dens_h1_phase_stage15", m_impl->kH1PhaseStage15},
            {"dens_h1_phase_stage15fast", m_impl->kH1PhaseStage15Fast},
            {"dens_h1_phase_stagec15", m_impl->kH1PhaseStage15C},
            {"dens_h1_phase_fillc15", m_impl->kH1PhaseFill15C},
            {"pack_h1_compact", m_impl->kH1PackCompact},
            {"pattern_stream", m_impl->kPatternStream},
            {"sample_ring_scores", m_impl->kSampleRing},
            {"sample_ring_scores_weighted", m_impl->kSampleRingWeighted},
            {"window_scores", m_impl->kWindowScores},
            {"multi_farm_top_candidates", m_impl->kMultiFarmTopK},
            {"multi_farm_micro_prefix_rows", m_impl->kMultiFarmMicroPrefixRows},
            {"multi_farm_micro_prefix_cols", m_impl->kMultiFarmMicroPrefixCols},
            {"multi_farm_local_search", m_impl->kMultiFarmLocalSearch},
            {"biome_weights_grid", m_impl->kBiomeWeights},
            {"fast_eval_positions", m_impl->kFastEval},
        };
        const int kernelCount = static_cast<int>(sizeof(kernels) / sizeof(kernels[0]));
        std::string missing, presentList;
        int missingCount = 0;
        for (const auto& k : kernels) {
            if (k.handle != nullptr) {
                if (!presentList.empty()) presentList += ",";
                presentList += k.name;
            } else {
                if (!missing.empty()) missing += ",";
                missing += k.name;
                ++missingCount;
            }
        }
        if (!missing.empty()) {
            log.fail("必需内核缺失 " + std::to_string(missingCount) + " 个: " + missing +
                     "（内核编译/创建失败或被诊断开关禁用；GPU 模式拒绝降级）");
            if (m_impl->kBiomeWeights == nullptr && !m_impl->biomeBuildError.empty())
                log.info("biome_weights_grid 构建信息: " + m_impl->biomeBuildError);
            return finish();
        }
        log.pass("必需内核全部存在（" + std::to_string(kernelCount) + " 个）: " + presentList);

        const int64_t javaSeed = 0x123456789ABCDEFLL;
        const int64_t javaSeedNeg = -1234567890123456789LL;

        // ---- (a) Java / Bedrock 字节扫描 + 打包字扫描（负坐标、非 64 对齐、尾 word） ----
        struct JavaScanCase {
            int64_t seed;
            int minX, minZ, w, h;
            const char* tag;
        };
        const JavaScanCase javaCases[] = {
            {javaSeed, -75, -5, 77, 6, "Java-A"},
            {javaSeedNeg, 61, -2, 70, 3, "Java-B(负种子)"},
            {javaSeed, -64, 3, 64, 2, "Java-C(64对齐)"},
        };
        for (const auto& c : javaCases) {
            scCheckByteScan(log, *this, false, c.seed, c.minX, c.minZ, c.w, c.h, c.tag);
            scCheckWordScan(log, *this, false, c.seed, c.minX, c.minZ, c.w, c.h, c.tag);
        }
        struct BedrockScanCase {
            int minX, minZ, w, h;
            const char* tag;
        };
        const BedrockScanCase bedrockCases[] = {
            {-130, -4, 129, 3, "Bedrock-A(w=129→wpr=3)"},
            {63, -1, 70, 2, "Bedrock-B(w=70, 跨64)"},
            {0, 0, 64, 1, "Bedrock-C(64对齐)"},
        };
        for (const auto& c : bedrockCases) {
            scCheckByteScan(log, *this, true, 0, c.minX, c.minZ, c.w, c.h, c.tag);
            scCheckWordScan(log, *this, true, 0, c.minX, c.minZ, c.w, c.h, c.tag);
        }
        // 相位复用打包字内核（scan_java_words_phase4/8/15；原型开关临时开启）
        scCheckPhaseWords(log, *this, javaSeed);

        // ---- (b) window_scores ----
        scCheckWindowScores(log, *this);
        // ---- (c) multi_farm_top_candidates ----
        scCheckMultiFarmTopK(log, *this);
        // ---- (c0) v3.19.x：fast_eval_positions（快速档逐位置 GPU 评估）----
        scCheckFastEval(log, *this);
        // ---- (c1) v3.19.y：multi_farm_local_search（GPU 局域交换 + 精确并集评分）----
        scCheckMultiFarmLocalSearch(log, *this);
        // ---- (c2) v3.19.x：biome_weights_grid（Java 1.18+ 群系权重）----
        scCheckBiomeWeights(log, *this);
        // ---- (d) sample_ring_scores / annulus_cov / pattern_stream ----
        scCheckSampleRing(log, *this, javaSeed);
        scCheckSampleRingWeighted(log, *this, javaSeed);
        scCheckAnnulus(log, *this);
        scCheckPatternStream(log, *this, javaSeed);

        // ---- density_stream_h1（g=15 Java）与 density_stream（g=8 Java + Bedrock） ----
        // 先跑 g=15：让 scanWindowCounts 的「H1 已启用」一次性日志如实记录；同时用线程级
        // 覆盖暂时关闭 H1 相位分派（小区域覆盖效率不满足生产门禁），确保本项针对
        // density_stream_h1（旧 H1）内核做 parity；相位内核随后单独自检。
        const bool h1Requested = ringH1Requested();
        if (h1Requested) {
            ScopedH1ThreadOverride noPhaseDispatch(-1);
            scCheckWindowCounts(log, *this, false, javaSeed, 15, "density_stream_h1");
        } else {
            log.skip("density_stream_h1 数值对拍：SLIME_RING_H1=0 已禁用 H1（内核存在性已检查；"
                     "g=15 走 density_stream 基线并同样对拍）");
            scCheckWindowCounts(log, *this, false, javaSeed, 15, "density_stream");
        }
        scCheckWindowCounts(log, *this, false, javaSeed, 8, "density_stream");
        scCheckWindowCounts(log, *this, true, 0, 8, "density_stream");

        // ---- H1 相位 fill1/stage1 + fill15/stage15；packed fillc15/stagec15 ----
        scCheckH1Phase(log, *this, javaSeed);
        scCheckH1PhaseScanCounts(log, *this, javaSeed);
        log.skip("dens_h1_phase_stage15fast 数值对拍：fast-stage 原型未接入任何生产路径（内核注释标注"
                 "存在已知命中多重集 bug），按 v3.19.0 要求仅做存在性检查");

        // ---- pack_h1_compact 独立对拍（直接派发；groups=2, planeWords=7 的小输入） ----
        {
            const int groups = 2, planeWords = 7;
            const size_t srcN = static_cast<size_t>(groups) * 30u * static_cast<size_t>(planeWords);
            std::vector<uint32_t> src(srcN);
            uint64_t rng = 0x5EEDC0FFEE123457ULL;
            for (size_t i = 0; i < srcN; ++i) src[i] = static_cast<uint32_t>(scRand(rng));
            std::vector<uint32_t> want(static_cast<size_t>(groups) * 16u * static_cast<size_t>(planeWords), 0);
            for (int g = 0; g < groups; ++g) {
                for (int idx = 0; idx < planeWords; ++idx) {
                    uint32_t parity = 0;
                    for (int b = 0; b < 15; ++b) {
                        const size_t a0 = static_cast<size_t>(g) * 30u * static_cast<size_t>(planeWords) +
                                          static_cast<size_t>(b) * static_cast<size_t>(planeWords) +
                                          static_cast<size_t>(idx);
                        const size_t a1 = static_cast<size_t>(g) * 30u * static_cast<size_t>(planeWords) +
                                          static_cast<size_t>(15 + b) * static_cast<size_t>(planeWords) +
                                          static_cast<size_t>(idx);
                        const uint32_t uni = src[a0] | src[a1];
                        want[static_cast<size_t>(g) * 16u * static_cast<size_t>(planeWords) +
                             static_cast<size_t>(b) * static_cast<size_t>(planeWords) +
                             static_cast<size_t>(idx)] = uni;
                        if ((b & 1) == 0) parity |= src[a1];
                        else parity |= (~src[a1]) & uni;
                    }
                    want[static_cast<size_t>(g) * 16u * static_cast<size_t>(planeWords) +
                         15u * static_cast<size_t>(planeWords) + static_cast<size_t>(idx)] = parity;
                }
            }
            cl_int rc = CL_SUCCESS;
            cl_mem dSrc = m_impl->api.pfnCreateBuffer(
                m_impl->ctx, CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR, srcN * sizeof(uint32_t), src.data(), &rc);
            cl_mem dDst = nullptr;
            if (dSrc && rc == CL_SUCCESS) {
                dDst = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_WRITE,
                                                   want.size() * sizeof(uint32_t), nullptr, &rc);
            }
            std::vector<uint32_t> got(want.size(), 0);
            bool ok = dSrc && dDst && rc == CL_SUCCESS;
            const int groupsArg = groups, wordsArg = planeWords;
            if (ok) {
                ok = m_impl->api.pfnSetKernelArg(m_impl->kH1PackCompact, 0, sizeof(cl_mem), &dSrc) == CL_SUCCESS &&
                     m_impl->api.pfnSetKernelArg(m_impl->kH1PackCompact, 1, sizeof(cl_mem), &dDst) == CL_SUCCESS &&
                     m_impl->api.pfnSetKernelArg(m_impl->kH1PackCompact, 2, sizeof(int), &groupsArg) == CL_SUCCESS &&
                     m_impl->api.pfnSetKernelArg(m_impl->kH1PackCompact, 3, sizeof(int), &wordsArg) == CL_SUCCESS;
            }
            if (ok) {
                const size_t global = static_cast<size_t>(groups) * static_cast<size_t>(planeWords);
                ok = m_impl->api.pfnEnqueueNDRangeKernel(m_impl->queue, m_impl->kH1PackCompact, 1, nullptr, &global,
                                                         nullptr, 0, nullptr, nullptr) == CL_SUCCESS;
            }
            if (ok) {
                ok = m_impl->api.pfnEnqueueReadBuffer(m_impl->queue, dDst, CL_TRUE, 0,
                                                      want.size() * sizeof(uint32_t), got.data(), 0, nullptr,
                                                      nullptr) == CL_SUCCESS;
            }
            if (dSrc) m_impl->api.pfnReleaseMemObject(dSrc);
            if (dDst) m_impl->api.pfnReleaseMemObject(dDst);
            size_t mism = 0;
            if (ok) {
                for (size_t i = 0; i < want.size(); ++i) {
                    if (got[i] != want[i]) ++mism;
                }
            }
            if (!ok) {
                log.fail("pack_h1_compact 独立对拍执行失败");
            } else if (mism != 0) {
                log.fail("pack_h1_compact 与 CPU 打包公式不一致: " + std::to_string(mism) + "/" +
                         std::to_string(want.size()) + " 字");
            } else {
                log.pass("pack_h1_compact：groups=2 × planeWords=7 → 224 字（30 平面压 16 平面 + parity）与 CPU 公式逐位一致");
            }
        }

        // ---- (e) 有界分配 / 写入 / 回读契约探针（与搜索范围无关；≤64MiB，按 maxMemAlloc 收缩） ----
        {
            const uint64_t kProbeCap = 64ULL * 1024ULL * 1024ULL;
            uint64_t wantBytes = kProbeCap;
            if (m_device.maxMemAllocBytes > 0) {
                wantBytes = (std::min)(wantBytes, m_device.maxMemAllocBytes / 2ULL);
            }
            wantBytes -= wantBytes % sizeof(uint32_t);
            if (wantBytes < 1024ULL * 1024ULL) {
                log.fail("单次分配上限过小（CL_DEVICE_MAX_MEM_ALLOC_SIZE=" +
                         std::to_string(m_device.maxMemAllocBytes) + "），无法完成有界分配/回读探针");
            } else {
                const size_t words = static_cast<size_t>(wantBytes / sizeof(uint32_t));
                std::vector<uint32_t> src(words), got(words, 0);
                for (size_t i = 0; i < words; ++i) {
                    src[i] = static_cast<uint32_t>(i * 2654435761u) ^ static_cast<uint32_t>(i >> 7);
                }
                cl_int rc = CL_SUCCESS;
                cl_mem buf = m_impl->api.pfnCreateBuffer(m_impl->ctx, CL_MEM_READ_WRITE,
                                                         static_cast<size_t>(wantBytes), nullptr, &rc);
                bool ok = buf != nullptr && rc == CL_SUCCESS;
                if (ok) {
                    ok = m_impl->api.pfnEnqueueWriteBuffer(m_impl->queue, buf, CL_TRUE, 0,
                                                           static_cast<size_t>(wantBytes), src.data(), 0, nullptr,
                                                           nullptr) == CL_SUCCESS;
                }
                if (ok) {
                    ok = m_impl->api.pfnEnqueueReadBuffer(m_impl->queue, buf, CL_TRUE, 0,
                                                          static_cast<size_t>(wantBytes), got.data(), 0, nullptr,
                                                          nullptr) == CL_SUCCESS;
                }
                if (buf) m_impl->api.pfnReleaseMemObject(buf);
                size_t mism = 0;
                if (ok) {
                    for (size_t i = 0; i < words; ++i) {
                        if (got[i] != src[i]) ++mism;
                    }
                }
                if (!ok) {
                    log.fail("分配/回读探针失败：" + std::to_string(wantBytes / (1024ULL * 1024ULL)) +
                             " MiB CL_MEM_READ_WRITE 缓冲创建/写入/阻塞回读错误 rc=" +
                             std::to_string(static_cast<int>(rc)) + "（" + clErrorText(rc) + "）");
                } else if (mism != 0) {
                    log.fail("分配/回读探针回读数据不一致: " + std::to_string(mism) + "/" + std::to_string(words) +
                             " 字");
                } else {
                    log.pass("分配/回读探针：" + std::to_string(wantBytes / (1024ULL * 1024ULL)) +
                             " MiB CL_MEM_READ_WRITE 输出缓冲创建成功、写入并阻塞回读逐字一致"
                             "（上限 64 MiB，且按 maxMemAlloc/2 收缩；与搜索范围无关）");
                }
            }
        }
    } catch (const std::exception& ex) {
        log.fail(std::string("GPU 自检异常: ") + ex.what());
    } catch (...) {
        log.fail("GPU 自检异常: 未知错误");
    }
    return finish();
}

} // namespace slimegpu
