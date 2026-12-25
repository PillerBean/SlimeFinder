// GpuSession.cpp - GPU 加速会话实现
#include "gpu/GpuSession.h"
#include "core/JavaRare.h"            // 相位复用打包字路径的 rare-rejection 修正
#include "core/MultiFarmGpuLimits.h" // v3.15.3：多人农场 GPU 窗口得分候选上限（显存自适应）
#include "utils/SehGuard.h"
#include "gpu/ClApi.h"
#include "slime_kernel_embed.h" // 生成的 kSlimeKernelSource（源自 slime_kernel.cl）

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

    info.isGpu = (type & CL_DEVICE_TYPE_GPU) != 0;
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
    cl_kernel kWindowScores = nullptr;  // v3.15.1 多人农场窗口加权得分
    cl_kernel kMultiFarmTopK = nullptr; // v3.18.5 多人农场穷举候选池 top-K
    cl_kernel kBedrock = nullptr;
    cl_mem outBuf = nullptr;
    size_t outCap = 0;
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
    if (m_impl->kWindowScores) m_impl->api.pfnReleaseKernel(m_impl->kWindowScores);
    if (m_impl->kMultiFarmTopK) m_impl->api.pfnReleaseKernel(m_impl->kMultiFarmTopK);
    if (m_impl->prefBuf) m_impl->api.pfnReleaseMemObject(m_impl->prefBuf);
    if (m_impl->kBedrock) m_impl->api.pfnReleaseKernel(m_impl->kBedrock);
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
    const bool dbg = dbgEnv();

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

        const cl_device_type kinds[2] = {CL_DEVICE_TYPE_GPU, CL_DEVICE_TYPE_CPU};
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
                                          (kind & CL_DEVICE_TYPE_GPU) ? "GPU" : "CPU", (int)drc);
                    continue;
                }
                std::vector<cl_device_id> devs(nd);
                if (trial.pfnGetDeviceIDs(plat, kind, nd, devs.data(), &nd) != CL_SUCCESS) continue;
                if (dbg) std::fprintf(stderr, "[gpu-dbg]       devs %s=%u\n",
                                      (kind & CL_DEVICE_TYPE_GPU) ? "GPU" : "CPU", nd);
                for (cl_device_id dev : devs) {
                    if (dbg) {
                        std::string dn = queryDeviceString(trial, dev, CL_DEVICE_NAME);
                        cl_bool av = CL_FALSE;
                        trial.pfnGetDeviceInfo(dev, CL_DEVICE_AVAILABLE, sizeof(av), &av, nullptr);
                        std::fprintf(stderr, "[gpu-dbg]         dev \"%s\" available=%d\n", dn.c_str(), (int)av);
                    }
                    GpuDeviceInfo info;
                    if (!fillDeviceInfo(trial, plat, kind, dev, info)) continue;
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
        m_lastError = "未找到可用的 OpenCL 设备（已尝试 " + std::to_string(modules.size()) + " 个模块）";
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
    m_impl->kJava = m_impl->api.pfnCreateKernel(m_impl->program, "scan_java_slime", &rc);
    if (!m_impl->kJava || rc != CL_SUCCESS) {
        m_lastError = std::string("clCreateKernel(scan_java_slime) 失败: ") + clErrorText(rc);
        if (err) *err = m_lastError;
        return false;
    }
    // v3.7.3：打包字内核（可选增强；创建失败则引擎自动用字节路径）
    m_impl->kJavaWords = m_impl->api.pfnCreateKernel(m_impl->program, "scan_java_words", &rc);
    if (rc != CL_SUCCESS) m_impl->kJavaWords = nullptr;

    // v3.16.x 原型：相位复用打包字内核（默认关闭；创建失败时 scanJavaWordsPhase 返回 false）
    m_impl->kJavaWordsPhase4 =
        m_impl->api.pfnCreateKernel(m_impl->program, "scan_java_words_phase4", &rc);
    if (rc != CL_SUCCESS) m_impl->kJavaWordsPhase4 = nullptr;
    m_impl->kJavaWordsPhase8 =
        m_impl->api.pfnCreateKernel(m_impl->program, "scan_java_words_phase8", &rc);
    if (rc != CL_SUCCESS) m_impl->kJavaWordsPhase8 = nullptr;
    m_impl->kJavaWordsPhase15 =
        m_impl->api.pfnCreateKernel(m_impl->program, "scan_java_words_phase15", &rc);
    if (rc != CL_SUCCESS) m_impl->kJavaWordsPhase15 = nullptr;

    m_impl->kBedrockWords = m_impl->api.pfnCreateKernel(m_impl->program, "scan_bedrock_words", &rc);
    if (rc != CL_SUCCESS) m_impl->kBedrockWords = nullptr;

    // v3.7.6：环形覆盖内核（可选增强）
    m_impl->kAnnulus = m_impl->api.pfnCreateKernel(m_impl->program, "annulus_cov", &rc);
    if (rc != CL_SUCCESS) m_impl->kAnnulus = nullptr;

    // v3.8.1：流式密度匹配内核（可选增强）
    m_impl->kDensityStream = m_impl->api.pfnCreateKernel(m_impl->program, "density_stream", &rc);
    if (rc != CL_SUCCESS) m_impl->kDensityStream = nullptr;
    // v3.14.0 H1：认证式两级预筛内核（默认启用；g=15 且非 early-stop 时选用；不可用自动回退）
    m_impl->kDensityStreamH1 = m_impl->api.pfnCreateKernel(m_impl->program, "density_stream_h1", &rc);
    if (rc != CL_SUCCESS) m_impl->kDensityStreamH1 = nullptr;
    // v3.16.x 原型：H1 相位复用 fill/stage（默认关闭；创建失败时 h1PhaseGroups 返回 false）
    m_impl->kH1PhaseFill1 = m_impl->api.pfnCreateKernel(m_impl->program, "dens_h1_phase_fill1", &rc);
    if (rc != CL_SUCCESS) m_impl->kH1PhaseFill1 = nullptr;
    m_impl->kH1PhaseFill15 = m_impl->api.pfnCreateKernel(m_impl->program, "dens_h1_phase_fill15", &rc);
    if (rc != CL_SUCCESS) m_impl->kH1PhaseFill15 = nullptr;
    m_impl->kH1PhaseStage1 = m_impl->api.pfnCreateKernel(m_impl->program, "dens_h1_phase_stage1", &rc);
    if (rc != CL_SUCCESS) m_impl->kH1PhaseStage1 = nullptr;
    m_impl->kH1PhaseStage15 = m_impl->api.pfnCreateKernel(m_impl->program, "dens_h1_phase_stage15", &rc);
    if (rc != CL_SUCCESS) m_impl->kH1PhaseStage15 = nullptr;
    m_impl->kH1PhaseStage15Fast = m_impl->api.pfnCreateKernel(m_impl->program, "dens_h1_phase_stage15fast", &rc);
    if (rc != CL_SUCCESS) m_impl->kH1PhaseStage15Fast = nullptr;
    m_impl->kH1PhaseStage15C = m_impl->api.pfnCreateKernel(m_impl->program, "dens_h1_phase_stage15c", &rc);
    if (rc != CL_SUCCESS) m_impl->kH1PhaseStage15C = nullptr;
    m_impl->kH1PhaseFill15C = m_impl->api.pfnCreateKernel(m_impl->program, "dens_h1_phase_fillc15", &rc);
    if (rc != CL_SUCCESS) m_impl->kH1PhaseFill15C = nullptr;
    m_impl->kH1PackCompact = m_impl->api.pfnCreateKernel(m_impl->program, "pack_h1_compact", &rc);
    if (rc != CL_SUCCESS) m_impl->kH1PackCompact = nullptr;
    m_impl->kPatternStream = m_impl->api.pfnCreateKernel(m_impl->program, "pattern_stream", &rc);
    if (rc != CL_SUCCESS) m_impl->kPatternStream = nullptr;
    m_impl->kSampleRing = m_impl->api.pfnCreateKernel(m_impl->program, "sample_ring_scores", &rc);
    if (rc != CL_SUCCESS) m_impl->kSampleRing = nullptr;
    m_impl->kWindowScores = m_impl->api.pfnCreateKernel(m_impl->program, "window_scores", &rc);
    if (rc != CL_SUCCESS) m_impl->kWindowScores = nullptr;
    m_impl->kMultiFarmTopK = m_impl->api.pfnCreateKernel(m_impl->program, "multi_farm_top_candidates", &rc);
    if (rc != CL_SUCCESS) m_impl->kMultiFarmTopK = nullptr;

    m_impl->kBedrock = m_impl->api.pfnCreateKernel(m_impl->program, "scan_bedrock_slime", &rc);
    if (!m_impl->kBedrock || rc != CL_SUCCESS) {
        m_lastError = std::string("clCreateKernel(scan_bedrock_slime) 失败: ") + clErrorText(rc);
        if (err) *err = m_lastError;
        return false;
    }
    // v3.3.1：GPU 密度匹配内核开发已暂停（代码移至 src/gpu/experimental/，作为 v3.4.0 起点），
    // 本模块只保留扫描内核；密度匹配恒走 CPU 路径（引擎侧接口默认返回 false）。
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
    if (poolN < 1 || poolN > 32) {
        if (err) *err = "GPU 多人农场 top-K 参数非法：poolN 必须在 1..32";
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

} // namespace slimegpu
