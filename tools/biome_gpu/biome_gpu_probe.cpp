// biome_gpu_probe.cpp - standalone feasibility prototype: Java 1.18+ biome
// sampling and spawn weights on the GPU.
//
// What it does:
//   * Builds the 1.18+ biome noise tables / spline tree / biome tree for the
//     selected Java version and uploads them to OpenCL.
//   * Runs the ported cubiomes sampler over a grid of block coordinates and
//     compares every biome id and every spawn weight against the real CPU
//     reference (slime::BiomeMap + spawnWeight).
//   * Benchmarks GPU vs CPU for the three weight shapes used by the app:
//       - ring strict 1:4 weight area (Y=39, scale 4)
//       - multi-farm chunkWeight (Y=-63, scale 1, voronoi, 16-block stride)
//       - ring coarse ranking grid (rankingGridScale, SAMPLE_NO_SHIFT)
//
// Build: tools/biome_gpu/build_biome_gpu.cmd (standalone, does not touch the app
// CMake targets). Usage: biome_gpu_probe.exe [--quick] [--no-bench] [--kernel PATH]

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "gpu/ClApi.h"

#include "core/BiomeMap.h"
#include "core/SpawnWeights.h"

extern "C" {
#include "biomes.h"
#include "biomenoise.h"
#include "generator.h"
#include "layers.h"
}

// cubiomes' version tables (static const arrays). Included directly on the host
// side so no giant table is embedded in the OpenCL source.
#include "tables/btree18.h"
#include "tables/btree192.h"
#include "tables/btree19.h"
#include "tables/btree20.h"
#include "tables/btree21wd.h"
#include "tables/btree215.h"
#include "tables/btree262.h"
#include "tables/btree263.h"
#include "tables/btree264.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace slime;
using Clock = std::chrono::steady_clock;

static double nowMs()
{
    return std::chrono::duration<double, std::milli>(Clock::now().time_since_epoch()).count();
}

static void printVersionTable()
{
    std::printf("Java options (id label mc):\n");
    for (const auto& v : javaVersionOptions())
        std::printf("  %2d  %-8s mc=%d%s\n", v.id, v.label, v.cubiomesVersion,
                    v.cubiomesVersion >= MC_1_18 ? "  [1.18+ supported by prototype]" : "");
}

// ---------------------------------------------------------------------------
// biome tree selection (must mirror cubiomes climateToBiome)
// ---------------------------------------------------------------------------
struct BTab {
    const uint32_t* steps = nullptr;
    const int32_t* param = nullptr;
    const uint64_t* nodes = nullptr;
    int order = 0;
    int nParam = 0;
    int nNodes = 0;
};

#define MAKE_BTAB(NAME)                                                                  \
    do {                                                                                 \
        BTab t;                                                                          \
        t.steps = NAME##_steps;                                                          \
        t.param = &NAME##_param[0][0];                                                   \
        t.nodes = NAME##_nodes;                                                          \
        t.order = NAME##_order;                                                          \
        t.nParam = static_cast<int>(sizeof(NAME##_param) / sizeof(int32_t));             \
        t.nNodes = static_cast<int>(sizeof(NAME##_nodes) / sizeof(uint64_t));            \
        return t;                                                                        \
    } while (0)

static BTab pickBtree(int mc)
{
    if (mc >= MC_26_4) MAKE_BTAB(btree264);
    if (mc >= MC_26_3) MAKE_BTAB(btree263);
    if (mc >= MC_26_2) MAKE_BTAB(btree262);
    if (mc >= MC_1_21_5) MAKE_BTAB(btree215);
    if (mc >= MC_1_21_4) MAKE_BTAB(btree21wd);
    if (mc >= MC_1_20_6) MAKE_BTAB(btree20);
    if (mc >= MC_1_19_4) MAKE_BTAB(btree19);
    if (mc >= MC_1_19_2) MAKE_BTAB(btree192);
    MAKE_BTAB(btree18);
}

// ---------------------------------------------------------------------------
// GPU-side copies of cubiomes' per-seed tables
// ---------------------------------------------------------------------------
struct GpuData {
    std::vector<uint8_t> perm;    // nOct * 260
    std::vector<uint8_t> permH2;  // nOct
    std::vector<double> octData;  // nOct * 8: a,b,c,d2,t2,amp,lac,pad
    std::vector<int32_t> octStart; // 12: [2*noise + 0/1]
    std::vector<int32_t> octCount; // 12
    std::vector<double> noiseAmp;  // 6
    std::vector<float> splLoc;     // nodes * 12
    std::vector<float> splDer;     // nodes * 12
    std::vector<int32_t> splMeta;  // nodes * 14: len, typ, val[12]
    int splRoot = -1;
    std::vector<uint32_t> btSteps; // 8 (zero padded)
    std::vector<int32_t> btParam;
    std::vector<uint64_t> btNodes;
    int btLen = 0;
    int btOrder = 0;
    int btPlus1 = 0;
    uint64_t voronoiSha = 0;
    int nOct = 0;
};

static bool buildGpuData(int versionId, int64_t seed, const WorldGenOptions& wg, GpuData& d,
                         std::string& err)
{
    const JavaVersionOption* opt = nullptr;
    for (const auto& v : javaVersionOptions())
        if (v.id == versionId) opt = &v;
    if (!opt) {
        err = "unknown version id";
        return false;
    }
    if (opt->cubiomesVersion < MC_1_18) {
        err = "prototype only supports Java 1.18+ (cubiomes multi-noise)";
        return false;
    }
    if (wg.type == WorldGenType::SingleBiome) {
        err = "single-biome is trivial on CPU/GPU (constant); not part of this prototype";
        return false;
    }
    const uint32_t flags = wg.type == WorldGenType::LargeBiomes ? LARGE_BIOMES : 0u;

    Generator g;
    std::memset(&g, 0, sizeof(g));
    setupGenerator(&g, opt->cubiomesVersion, flags);
    applySeed(&g, DIM_OVERWORLD, static_cast<uint64_t>(seed));
    const BiomeNoise& bn = g.bn;

    // ---- perlin octaves ---------------------------------------------------
    int start[6][2] = {};
    int count[6][2] = {};
    int total = 0;
    for (int i = 0; i < 6; ++i) {
        for (int ab = 0; ab < 2; ++ab) {
            const OctaveNoise& on = ab == 0 ? bn.climate[i].octA : bn.climate[i].octB;
            start[i][ab] = on.octaves ? static_cast<int>(on.octaves - bn.oct) : 0;
            count[i][ab] = on.octcnt;
            total = std::max(total, start[i][ab] + count[i][ab]);
        }
    }
    if (total <= 0 || total > 46) {
        err = "unexpected octave count";
        return false;
    }
    d.nOct = total;
    d.perm.assign(static_cast<size_t>(total) * 260, 0);
    d.permH2.assign(static_cast<size_t>(total), 0);
    d.octData.assign(static_cast<size_t>(total) * 8, 0.0);
    for (int k = 0; k < total; ++k) {
        const PerlinNoise& p = bn.oct[k];
        std::memcpy(d.perm.data() + static_cast<size_t>(k) * 260, p.d, 257);
        d.permH2[static_cast<size_t>(k)] = p.h2;
        double* od = d.octData.data() + static_cast<size_t>(k) * 8;
        od[0] = p.a;
        od[1] = p.b;
        od[2] = p.c;
        od[3] = p.d2;
        od[4] = p.t2;
        od[5] = p.amplitude;
        od[6] = p.lacunarity;
        od[7] = 0.0;
    }
    d.octStart.assign(12, 0);
    d.octCount.assign(12, 0);
    d.noiseAmp.assign(6, 1.0);
    for (int i = 0; i < 6; ++i) {
        d.octStart[2 * i + 0] = start[i][0];
        d.octStart[2 * i + 1] = start[i][1];
        d.octCount[2 * i + 0] = count[i][0];
        d.octCount[2 * i + 1] = count[i][1];
        d.noiseAmp[i] = bn.climate[i].amplitude;
    }

    // ---- continentalness spline tree --------------------------------------
    const SplineStack& ss = bn.ss;
    constexpr int NS = 42;
    constexpr int NF = 151;
    constexpr int NN = NS + NF;
    d.splLoc.assign(static_cast<size_t>(NN) * 12, 0.0f);
    d.splDer.assign(static_cast<size_t>(NN) * 12, 0.0f);
    d.splMeta.assign(static_cast<size_t>(NN) * 14, 0);

    const uintptr_t stk0 = reinterpret_cast<uintptr_t>(&ss.stack[0]);
    const uintptr_t stk1 = reinterpret_cast<uintptr_t>(&ss.stack[NS]);
    const uintptr_t fst0 = reinterpret_cast<uintptr_t>(&ss.fstack[0]);
    const uintptr_t fst1 = reinterpret_cast<uintptr_t>(&ss.fstack[NF]);
    auto mapPtr = [&](const Spline* p) -> int {
        if (!p) return -1;
        const uintptr_t u = reinterpret_cast<uintptr_t>(p);
        if (u >= stk0 && u < stk1) return static_cast<int>((u - stk0) / sizeof(Spline));
        if (u >= fst0 && u < fst1)
            return NS + static_cast<int>((u - fst0) / sizeof(FixSpline));
        return -1;
    };
    for (int i = 0; i < NS; ++i) {
        const Spline& s = ss.stack[i];
        const int base = i * 14;
        const int n = std::max(0, std::min(s.len, 12));
        d.splMeta[base] = s.len;
        d.splMeta[base + 1] = s.typ;
        for (int j = 0; j < 12; ++j) {
            d.splLoc[static_cast<size_t>(i) * 12 + j] = s.loc[j];
            d.splDer[static_cast<size_t>(i) * 12 + j] = s.der[j];
            if (j < n) d.splMeta[base + 2 + j] = mapPtr(s.val[j]);
            else d.splMeta[base + 2 + j] = -1;
        }
    }
    for (int k = 0; k < NF; ++k) {
        const int i = NS + k;
        const FixSpline* f = reinterpret_cast<const FixSpline*>(&ss.fstack[k]);
        const int base = i * 14;
        d.splMeta[base] = 1;
        d.splMeta[base + 1] = 0;
        d.splLoc[static_cast<size_t>(i) * 12] = f->val;
        for (int j = 0; j < 12; ++j) d.splMeta[base + 2 + j] = -1;
    }
    d.splRoot = mapPtr(bn.sp);
    if (d.splRoot < 0) {
        err = "bad spline root";
        return false;
    }

    // ---- biome tree -------------------------------------------------------
    const BTab bt = pickBtree(opt->cubiomesVersion);
    d.btSteps.assign(8, 0);
    d.btLen = bt.nNodes;
    d.btOrder = bt.order;
    d.btPlus1 = opt->cubiomesVersion >= MC_26_4 ? 1 : 0;
    // steps arrays have 5 or 6 entries and end with a 0 sentinel.
    for (int i = 0; i < 8; ++i) {
        d.btSteps[static_cast<size_t>(i)] = bt.steps[i];
        if (bt.steps[i] == 0) break;
    }
    d.btParam.assign(bt.param, bt.param + bt.nParam);
    d.btNodes.assign(bt.nodes, bt.nodes + bt.nNodes);
    d.voronoiSha = getVoronoiSHA(static_cast<uint64_t>(seed));

    if (bt.nNodes > 65535) {
        err = "biome tree longer than uint16 inner-node index (prototype assumption)";
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// OpenCL plumbing
// ---------------------------------------------------------------------------
struct Ocl {
    slimegpu::ClApi api;
    cl_platform_id plat = nullptr;
    cl_device_id dev = nullptr;
    cl_context ctx = nullptr;
    cl_command_queue q = nullptr;
    cl_program prog = nullptr;
    cl_kernel k = nullptr;
    cl_kernel kDebug = nullptr;
    std::string devName, devVendor, devVersion;
    size_t maxWg = 64;
    uint64_t globalBytes = 0;
    uint64_t maxAlloc = 0;
    uint32_t cu = 0;
    uint32_t clockMhz = 0;
    bool hasFp64 = false;

    template <typename T>
    T info(cl_device_info p, T def) const
    {
        T v = def;
        size_t n = 0;
        if (api.pfnGetDeviceInfo(dev, p, sizeof(T), &v, &n) != CL_SUCCESS) return def;
        return v;
    }

    std::string strInfo(cl_device_info p) const
    {
        size_t n = 0;
        if (api.pfnGetDeviceInfo(dev, p, 0, nullptr, &n) != CL_SUCCESS || n == 0) return {};
        std::string s(n, '\0');
        if (api.pfnGetDeviceInfo(dev, p, n, s.data(), nullptr) != CL_SUCCESS) return {};
        while (!s.empty() && s.back() == '\0') s.pop_back();
        return s;
    }

    bool init(const std::string& kernelPath, std::string& err)
    {
        std::vector<std::string> mods;
        slimegpu::collectCandidateModules(mods);
        bool loaded = false;
        for (const auto& m : mods) {
            if (!api.openModule(m)) continue;
            cl_uint np = 0;
            if (api.pfnGetPlatformIDs(0, nullptr, &np) == CL_SUCCESS && np > 0) {
                loaded = true;
                break;
            }
            api.closeModule();
        }
        if (!loaded) {
            err = "no OpenCL platform/module";
            return false;
        }
        cl_uint np = 0;
        api.pfnGetPlatformIDs(0, nullptr, &np);
        std::vector<cl_platform_id> plats(np);
        api.pfnGetPlatformIDs(np, plats.data(), nullptr);
        for (const auto& pl : plats) {
            cl_uint nd = 0;
            if (api.pfnGetDeviceIDs(pl, CL_DEVICE_TYPE_GPU, 0, nullptr, &nd) != CL_SUCCESS || !nd) continue;
            std::vector<cl_device_id> ds(nd);
            api.pfnGetDeviceIDs(pl, CL_DEVICE_TYPE_GPU, nd, ds.data(), nullptr);
            for (auto d : ds) {
                dev = d;
                plat = pl;
                devName = strInfo(CL_DEVICE_NAME);
                devVendor = strInfo(CL_DEVICE_VENDOR);
                devVersion = strInfo(CL_DEVICE_VERSION);
                const std::string ext = strInfo(CL_DEVICE_EXTENSIONS);
                hasFp64 = ext.find("cl_khr_fp64") != std::string::npos;
                if (!hasFp64) { dev = nullptr; continue; }
                cl_bool avail = 0;
                api.pfnGetDeviceInfo(d, CL_DEVICE_AVAILABLE, sizeof(avail), &avail, nullptr);
                if (avail) break;
                dev = nullptr;
            }
            if (dev) break;
        }
        if (!dev) {
            err = "no available GPU device supporting cl_khr_fp64";
            return false;
        }
        maxWg = info<size_t>(CL_DEVICE_MAX_WORK_GROUP_SIZE, 64);
        globalBytes = info<cl_ulong>(CL_DEVICE_GLOBAL_MEM_SIZE, 0);
        maxAlloc = info<cl_ulong>(CL_DEVICE_MAX_MEM_ALLOC_SIZE, 0);
        cu = info<cl_uint>(CL_DEVICE_MAX_COMPUTE_UNITS, 0);
        clockMhz = info<cl_uint>(CL_DEVICE_MAX_CLOCK_FREQUENCY, 0);

        cl_int rc = CL_SUCCESS;
        cl_context_properties props[] = { CL_CONTEXT_PLATFORM,
                                          reinterpret_cast<cl_context_properties>(plat), 0 };
        ctx = api.pfnCreateContext(props, 1, &dev, nullptr, nullptr, &rc);
        if (!ctx) {
            err = std::string("clCreateContext: ") + slimegpu::clErrorText(rc);
            return false;
        }
        q = api.pfnCreateCommandQueue(ctx, dev, 0, &rc);
        if (!q) {
            err = std::string("clCreateCommandQueue: ") + slimegpu::clErrorText(rc);
            return false;
        }

        std::ifstream f(kernelPath, std::ios::binary);
        if (!f) {
            err = "cannot open kernel " + kernelPath;
            return false;
        }
        std::stringstream ss;
        ss << f.rdbuf();
        const std::string src = ss.str();
        const char* srcp = src.c_str();
        prog = api.pfnCreateProgramWithSource(ctx, 1, &srcp, nullptr, &rc);
        if (!prog) {
            err = std::string("clCreateProgramWithSource: ") + slimegpu::clErrorText(rc);
            return false;
        }
        const char* buildOptsEnv = std::getenv("BIOME_GPU_BUILD_OPTS");
        rc = api.pfnBuildProgram(prog, 1, &dev, buildOptsEnv ? buildOptsEnv : "-cl-std=CL2.0",
                                 nullptr, nullptr);
        size_t logLen = 0;
        api.pfnGetProgramBuildInfo(prog, dev, CL_PROGRAM_BUILD_LOG, 0, nullptr, &logLen);
        std::string log(logLen, '\0');
        if (logLen) api.pfnGetProgramBuildInfo(prog, dev, CL_PROGRAM_BUILD_LOG, logLen, log.data(), nullptr);
        while (!log.empty() && log.back() == '\0') log.pop_back();
        if (rc != CL_SUCCESS) {
            err = std::string("clBuildProgram failed: ") + slimegpu::clErrorText(rc) + "\n" + log;
            return false;
        }
        if (!log.empty() && log.find("warning") != std::string::npos)
            std::printf("[opencl build log]\n%s\n", log.c_str());
        k = api.pfnCreateKernel(prog, "biome_grid", &rc);
        if (!k) {
            err = std::string("clCreateKernel: ") + slimegpu::clErrorText(rc);
            return false;
        }
        kDebug = api.pfnCreateKernel(prog, "biome_debug", &rc); // optional diagnostics
        return true;
    }

    void shutdown()
    {
        if (kDebug) api.pfnReleaseKernel(kDebug);
        if (k) api.pfnReleaseKernel(k);
        if (prog) api.pfnReleaseProgram(prog);
        if (q) api.pfnReleaseCommandQueue(q);
        if (ctx) api.pfnReleaseContext(ctx);
        api.closeModule();
    }

    cl_mem makeBuf(cl_mem_flags flags, size_t bytes, const void* ptr)
    {
        cl_int rc = CL_SUCCESS;
        cl_mem m = api.pfnCreateBuffer(ctx, flags | (ptr ? CL_MEM_COPY_HOST_PTR : 0),
                                       std::max<size_t>(bytes, 4), const_cast<void*>(ptr), &rc);
        if (!m) {
            std::fprintf(stderr, "clCreateBuffer(%zu) failed: %s\n", bytes, slimegpu::clErrorText(rc));
        }
        return m;
    }

};

static bool setMemArg(Ocl& ocl, cl_uint idx, cl_mem m)
{
    return ocl.api.pfnSetKernelArg(ocl.k, idx, sizeof(cl_mem), &m) == CL_SUCCESS;
}
template <typename T>
static bool setScalarArg(Ocl& ocl, cl_uint idx, const T& v)
{
    return ocl.api.pfnSetKernelArg(ocl.k, idx, sizeof(T), &v) == CL_SUCCESS;
}

// ---------------------------------------------------------------------------
// grid parameters and GPU run
// ---------------------------------------------------------------------------
struct Grid {
    int originX = 0;
    int originZ = 0;
    int yBlock = 39;
    int w = 0;
    int h = 0;
    int stepX = 4;
    int stepZ = 4;
    int scale = 4;
};

struct RunResult {
    std::vector<int32_t> biome;
    std::vector<double> weight;
    double kernelMs = 0;   // enqueue + clFinish (best of reps)
    double readMs = 0;     // enqueue read + finish (best of reps)
    double uploadMs = 0;   // buffer creation + writes + arg setup
    bool ok = false;
    std::string err;
};

static bool runGpu(Ocl& ocl, const GpuData& d, const std::vector<double>& weightLut,
                   const Grid& g, int reps, RunResult& out)
{
    out = RunResult{};
    const size_t n = static_cast<size_t>(g.w) * static_cast<size_t>(g.h);
    if (n == 0 || n > 0x7FFFFFFFULL) {
        out.err = "bad grid size";
        return false;
    }
    const double tu0 = nowMs();

    cl_mem mOutB = ocl.makeBuf(CL_MEM_WRITE_ONLY, n * sizeof(cl_int), nullptr);
    cl_mem mOutW = ocl.makeBuf(CL_MEM_WRITE_ONLY, n * sizeof(cl_double), nullptr);
    cl_mem mWlut = ocl.makeBuf(CL_MEM_READ_ONLY, weightLut.size() * sizeof(double), weightLut.data());
    cl_mem mOct = ocl.makeBuf(CL_MEM_READ_ONLY, d.octData.size() * sizeof(double), d.octData.data());
    cl_mem mPerm = ocl.makeBuf(CL_MEM_READ_ONLY, d.perm.size(), d.perm.data());
    cl_mem mH2 = ocl.makeBuf(CL_MEM_READ_ONLY, d.permH2.size(), d.permH2.data());
    cl_mem mOs = ocl.makeBuf(CL_MEM_READ_ONLY, d.octStart.size() * sizeof(int32_t), d.octStart.data());
    cl_mem mOc = ocl.makeBuf(CL_MEM_READ_ONLY, d.octCount.size() * sizeof(int32_t), d.octCount.data());
    cl_mem mAmp = ocl.makeBuf(CL_MEM_READ_ONLY, d.noiseAmp.size() * sizeof(double), d.noiseAmp.data());
    cl_mem mSl = ocl.makeBuf(CL_MEM_READ_ONLY, d.splLoc.size() * sizeof(float), d.splLoc.data());
    cl_mem mSd = ocl.makeBuf(CL_MEM_READ_ONLY, d.splDer.size() * sizeof(float), d.splDer.data());
    cl_mem mSm = ocl.makeBuf(CL_MEM_READ_ONLY, d.splMeta.size() * sizeof(int32_t), d.splMeta.data());
    cl_mem mBs = ocl.makeBuf(CL_MEM_READ_ONLY, d.btSteps.size() * sizeof(uint32_t), d.btSteps.data());
    cl_mem mBp = ocl.makeBuf(CL_MEM_READ_ONLY, d.btParam.size() * sizeof(int32_t), d.btParam.data());
    cl_mem mBn = ocl.makeBuf(CL_MEM_READ_ONLY, d.btNodes.size() * sizeof(uint64_t), d.btNodes.data());
    std::vector<cl_mem> mems = {mOutB, mOutW, mWlut, mOct, mPerm, mH2, mOs, mOc,
                                mAmp, mSl, mSd, mSm, mBs, mBp, mBn};
    bool ok = true;
    for (cl_mem m : mems)
        if (!m) ok = false;
    if (!ok) {
        out.err = "buffer allocation failed";
        for (cl_mem m : mems)
            if (m) ocl.api.pfnReleaseMemObject(m);
        return false;
    }

    cl_uint ai = 0;
    bool argsOk = true;
    argsOk &= setMemArg(ocl, ai++, mOutB);
    argsOk &= setMemArg(ocl, ai++, mOutW);
    argsOk &= setMemArg(ocl, ai++, mWlut);
    argsOk &= setMemArg(ocl, ai++, mOct);
    argsOk &= setMemArg(ocl, ai++, mPerm);
    argsOk &= setMemArg(ocl, ai++, mH2);
    argsOk &= setMemArg(ocl, ai++, mOs);
    argsOk &= setMemArg(ocl, ai++, mOc);
    argsOk &= setMemArg(ocl, ai++, mAmp);
    argsOk &= setMemArg(ocl, ai++, mSl);
    argsOk &= setMemArg(ocl, ai++, mSd);
    argsOk &= setMemArg(ocl, ai++, mSm);
    argsOk &= setMemArg(ocl, ai++, mBs);
    argsOk &= setMemArg(ocl, ai++, mBp);
    argsOk &= setMemArg(ocl, ai++, mBn);
    const cl_int btLen = d.btLen;
    const cl_int btOrder = d.btOrder;
    const cl_int btPlus1 = d.btPlus1;
    const cl_int splRoot = d.splRoot;
    const cl_ulong sha = static_cast<cl_ulong>(d.voronoiSha);
    const cl_int ox = g.originX, oz = g.originZ, yb = g.yBlock;
    const cl_int w = g.w, h = g.h, sx = g.stepX, sz = g.stepZ, sc = g.scale;
    argsOk &= setScalarArg(ocl, ai++, btLen);
    argsOk &= setScalarArg(ocl, ai++, btOrder);
    argsOk &= setScalarArg(ocl, ai++, btPlus1);
    argsOk &= setScalarArg(ocl, ai++, splRoot);
    argsOk &= setScalarArg(ocl, ai++, sha);
    argsOk &= setScalarArg(ocl, ai++, ox);
    argsOk &= setScalarArg(ocl, ai++, oz);
    argsOk &= setScalarArg(ocl, ai++, yb);
    argsOk &= setScalarArg(ocl, ai++, w);
    argsOk &= setScalarArg(ocl, ai++, h);
    argsOk &= setScalarArg(ocl, ai++, sx);
    argsOk &= setScalarArg(ocl, ai++, sz);
    argsOk &= setScalarArg(ocl, ai++, sc);
    if (!argsOk) {
        out.err = "clSetKernelArg failed";
        for (cl_mem m : mems) ocl.api.pfnReleaseMemObject(m);
        return false;
    }
    out.uploadMs = nowMs() - tu0;

    const size_t local = std::min<size_t>(64, ocl.maxWg ? ocl.maxWg : 64);
    size_t global = ((n + local - 1) / local) * local;
    double bestKernel = 1e300, bestRead = 1e300;
    for (int rep = 0; rep < std::max(1, reps); ++rep) {
        const double t0 = nowMs();
        cl_int rc = ocl.api.pfnEnqueueNDRangeKernel(ocl.q, ocl.k, 1, nullptr, &global, &local, 0, nullptr, nullptr);
        if (rc == CL_SUCCESS) rc = ocl.api.pfnFinish(ocl.q);
        const double t1 = nowMs();
        if (rc != CL_SUCCESS) {
            out.err = std::string("kernel launch failed: ") + slimegpu::clErrorText(rc);
            for (cl_mem m : mems) ocl.api.pfnReleaseMemObject(m);
            return false;
        }
        out.biome.assign(n, 0);
        out.weight.assign(n, 0.0);
        const double t2 = nowMs();
        rc = ocl.api.pfnEnqueueReadBuffer(ocl.q, mOutB, CL_TRUE, 0, n * sizeof(cl_int), out.biome.data(), 0, nullptr, nullptr);
        if (rc == CL_SUCCESS) rc = ocl.api.pfnEnqueueReadBuffer(ocl.q, mOutW, CL_TRUE, 0, n * sizeof(cl_double), out.weight.data(), 0, nullptr, nullptr);
        if (rc == CL_SUCCESS) rc = ocl.api.pfnFinish(ocl.q);
        const double t3 = nowMs();
        if (rc != CL_SUCCESS) {
            out.err = std::string("read failed: ") + slimegpu::clErrorText(rc);
            for (cl_mem m : mems) ocl.api.pfnReleaseMemObject(m);
            return false;
        }
        if (t1 - t0 < bestKernel) bestKernel = t1 - t0;
        if (t3 - t2 < bestRead) bestRead = t3 - t2;
    }
    out.kernelMs = bestKernel;
    out.readMs = bestRead;
    out.ok = true;
    for (cl_mem m : mems) ocl.api.pfnReleaseMemObject(m);
    return true;
}

// ---------------------------------------------------------------------------
// CPU reference
// ---------------------------------------------------------------------------
struct CpuRef {
    std::vector<int32_t> biome;
    std::vector<double> weight;
    double ms = 0;
    bool pointwise = false; // true: biomeAtY per cell (production chunkWeight)
    bool ok = false;
    std::string err;
};

static bool cpuReference(int versionId, int64_t seed, const WorldGenOptions& wg, const Grid& g,
                         const std::vector<double>& weightLut, CpuRef& out)
{
    out = CpuRef{};
    BiomeMap map;
    if (!map.init(versionId, seed, wg)) {
        out.err = "BiomeMap init failed";
        return false;
    }
    const size_t n = static_cast<size_t>(g.w) * static_cast<size_t>(g.h);
    out.biome.assign(n, 0);
    out.weight.assign(n, 0.0);
    const double t0 = nowMs();
    if (g.scale == 1) {
        // production callback: biomeAtY(bx, yBlock, bz, 1), one point at a time
        for (int iz = 0; iz < g.h; ++iz) {
            for (int ix = 0; ix < g.w; ++ix) {
                const int bx = g.originX + ix * g.stepX;
                const int bz = g.originZ + iz * g.stepZ;
                const int id = map.biomeAtY(bx, g.yBlock, bz, 1);
                out.biome[static_cast<size_t>(iz) * g.w + ix] = id;
            }
        }
        out.pointwise = true;
    } else {
        // genAreaAtY path: origin must be aligned to scale and step==scale
        std::vector<int> ids;
        if (!map.genAreaAtY(g.scale, g.originX, g.yBlock, g.originZ, g.w, g.h, ids) ||
            ids.size() != n) {
            out.err = "genAreaAtY failed";
            return false;
        }
        for (size_t i = 0; i < n; ++i) out.biome[i] = ids[i];
    }
    out.ms = nowMs() - t0;
    for (size_t i = 0; i < n; ++i) {
        const int id = out.biome[i];
        out.weight[i] = id < 0 ? 0.0 : (static_cast<size_t>(id) < weightLut.size() ? weightLut[static_cast<size_t>(id)] : 1.0);
    }
    out.ok = true;
    return true;
}

// ---------------------------------------------------------------------------
// test cases
// ---------------------------------------------------------------------------
struct Case {
    const char* label;
    int versionId;
    int64_t seed;
    WorldGenOptions wg;
    Grid g;
};

static int findVersionByLabel(const char* label)
{
    for (const auto& v : javaVersionOptions())
        if (std::strcmp(v.label, label) == 0) return v.id;
    return -1;
}

static int gFail = 0;

static bool checkCase(Ocl& ocl, const std::vector<double>& wlut, const Case& c, int reps = 2,
                      bool verbose = true)
{
    GpuData d;
    std::string err;
    if (!buildGpuData(c.versionId, c.seed, c.wg, d, err)) {
        std::printf("[FAIL] %-46s gpu-data: %s\n", c.label, err.c_str());
        ++gFail;
        return false;
    }
    RunResult gpu;
    if (!runGpu(ocl, d, wlut, c.g, reps, gpu)) {
        std::printf("[FAIL] %-46s gpu-run: %s\n", c.label, gpu.err.c_str());
        ++gFail;
        return false;
    }

    CpuRef cpu;
    if (!cpuReference(c.versionId, c.seed, c.wg, c.g, wlut, cpu)) {
        std::printf("[FAIL] %-46s cpu-ref: %s\n", c.label, cpu.err.c_str());
        ++gFail;
        return false;
    }

    const size_t n = gpu.biome.size();
    size_t badB = 0, badW = 0;
    int firstB[6] = {-1, -1, -1, -1, -1, -1};
    int firstCpu[6] = {0}, firstGpu[6] = {0};
    size_t nFirst = 0;
    size_t badWeightId = 0;
    for (size_t i = 0; i < n; ++i) {
        if (gpu.biome[i] != cpu.biome[i]) {
            if (nFirst < 6) {
                firstB[nFirst] = static_cast<int>(i);
                firstCpu[nFirst] = cpu.biome[i];
                firstGpu[nFirst] = gpu.biome[i];
                ++nFirst;
            }
            ++badB;
        }
        if (std::memcmp(&gpu.weight[i], &cpu.weight[i], sizeof(double)) != 0) {
            ++badW;
            if (badWeightId == 0) badWeightId = i;
        }
    }
    const bool ok = badB == 0 && badW == 0;
    if (ok) {
        if (verbose) {
            std::printf("[PASS] %-46s n=%-7zu cpu=%7.1fms gpuK=%6.2fms gpuR=%5.2fms up=%5.2fms | %s\n",
                        c.label, n, cpu.ms, gpu.kernelMs, gpu.readMs, gpu.uploadMs,
                        c.g.scale == 1 ? "pointwise biomeAtY" : "genAreaAtY");
        }
    } else {
        ++gFail;
        std::printf("[FAIL] %-46s n=%zu biomeMismatch=%zu weightMismatch=%zu\n", c.label, n,
                    badB, badW);
        for (size_t k = 0; k < nFirst; ++k) {
            const size_t i = static_cast<size_t>(firstB[k]);
            const int ix = static_cast<int>(i % c.g.w);
            const int iz = static_cast<int>(i / c.g.w);
            std::printf("       @ix=%d,iz=%d block=(%d,%d) y=%d: cpu=%d gpu=%d\n", ix, iz,
                        c.g.originX + ix * c.g.stepX, c.g.originZ + iz * c.g.stepZ, c.g.yBlock,
                        firstCpu[k], firstGpu[k]);
        }
        if (badWeightId) {
            const size_t i = badWeightId;
            std::printf("       first weight diff @i=%zu: id cpu/gpu=%d/%d w cpu=%.17g gpu=%.17g\n",
                        i, cpu.biome[i], gpu.biome[i], cpu.weight[i], gpu.weight[i]);
        }
    }
    return ok;
}

static WorldGenOptions WG_DEFAULT{};
static WorldGenOptions WG_LARGE{WorldGenType::LargeBiomes, 1};

static void runParitySuite(Ocl& ocl, const std::vector<double>& wlut, bool quick)
{
    std::printf("\n=== Parity: scale 4 ring/strict grid, all 1.18+ versions ===\n");
    // All Java 1.18+ options; 1.18.2, 1.19.x, 1.20.6, 1.21.x, 26.x.
    for (const auto& v : javaVersionOptions()) {
        if (v.cubiomesVersion < MC_1_18) continue;
        std::string label = std::string(v.label) + " scale4 Y=39 seed42";
        Grid g;
        g.originX = -512; g.originZ = -512; g.yBlock = 39;
        g.w = quick ? 24 : 48; g.h = g.w; g.stepX = 4; g.stepZ = 4; g.scale = 4;
        Case c{label.c_str(), v.id, 42, WG_DEFAULT, g};
        checkCase(ocl, wlut, c, 1);
    }

    std::printf("\n=== Parity: multi-farm chunkWeight (Y=-63, scale 1, 16 stride) ===\n");
    {
        // All 1.18+ versions (multi-farm is 1.18+ only in the app). Production
        // callback: biomeAtY(cx*16+8, -63, cz*16+8, 1) -> spawnWeight(Java).
        for (const auto& v : javaVersionOptions()) {
            if (v.cubiomesVersion < MC_1_18) continue;
            std::string label = std::string(v.label) + " multiFarm chunkWeight";
            Grid g;
            g.originX = -16 * 32 + 8; g.originZ = -16 * 32 + 8; g.yBlock = -63;
            g.w = quick ? 8 : 16; g.h = g.w; g.stepX = 16; g.stepZ = 16; g.scale = 1;
            Case c{label.c_str(), v.id, 42, WG_DEFAULT, g};
            checkCase(ocl, wlut, c, 1);
        }
        // seeds 0 / negative / huge, far coordinates, large seed (precision stress)
        struct VC { int id; int64_t seed; const char* label; };
        const VC extra[] = {
            { findVersionByLabel("1.20.6"), -1234567890123456LL, "1.20.6 multiFarm negative seed" },
            { findVersionByLabel("1.21.3"), 0, "1.21.3 multiFarm seed 0" },
            { findVersionByLabel("1.21.5"), 987654321098765LL, "1.21.5 multiFarm large seed" },
        };
        for (const auto& vc : extra) {
            Grid g;
            g.originX = 16 * 1000 + 8; g.originZ = -16 * 1000 + 8; g.yBlock = -63;
            g.w = quick ? 8 : 16; g.h = g.w; g.stepX = 16; g.stepZ = 16; g.scale = 1;
            Case c{vc.label, vc.id, vc.seed, WG_DEFAULT, g};
            checkCase(ocl, wlut, c, 1);
        }
        {
            Grid g;
            g.originX = 16 * 250000 + 8; g.originZ = 16 * (-250000) + 8; g.yBlock = -63;
            g.w = quick ? 8 : 16; g.h = g.w; g.stepX = 16; g.stepZ = 16; g.scale = 1;
            Case c{"1.21.3 multiFarm far (chunks +-250k)", findVersionByLabel("1.21.3"),
                   0x7FFFFFFFFFFFFFFFLL, WG_DEFAULT, g};
            checkCase(ocl, wlut, c, 1);
        }
        // dense 1:1 voronoi grid (no 16-stride): verifies contiguous voronoi
        // sampling, not only the sparse chunk-centre layout.
        {
            Grid g;
            g.originX = -4000; g.originZ = 4000; g.yBlock = -63;
            g.w = quick ? 8 : 16; g.h = g.w; g.stepX = 1; g.stepZ = 1; g.scale = 1;
            Case c{"1.21.3 scale1 dense voronoi Y=-63", findVersionByLabel("1.21.3"), 42,
                   WG_DEFAULT, g};
            checkCase(ocl, wlut, c, 1);
        }
    }

    std::printf("\n=== Parity: multi-farm large biomes + height-layer Y values ===\n");
    {
        Grid g;
        g.originX = -16 * 16 + 8; g.originZ = -16 * 16 + 8; g.yBlock = -63;
        g.w = quick ? 10 : 20; g.h = g.w; g.stepX = 16; g.stepZ = 16; g.scale = 1;
        Case c{"1.21.3 multiFarm large_biomes", findVersionByLabel("1.21.3"), 42, WG_LARGE, g};
        checkCase(ocl, wlut, c, 1);
    }
    for (int y : { 39, -63, -55, -47, -39 }) {
        for (int id : { findVersionByLabel("1.21.3"), findVersionByLabel("1.18.2") }) {
            std::string label = std::string(BiomeMap::labelForVersionId(id)) +
                                " ring scale4 Y=" + std::to_string(y);
            Grid g;
            g.originX = -2048; g.originZ = -2048; g.yBlock = y;
            g.w = quick ? 24 : 64; g.h = g.w; g.stepX = 4; g.stepZ = 4; g.scale = 4;
            Case c{label.c_str(), id, 42, WG_DEFAULT, g};
            checkCase(ocl, wlut, c, 1);
        }
    }

    std::printf("\n=== Parity: large biomes + weird coordinates ===\n");
    {
        Grid g;
        g.originX = -512; g.originZ = 512; g.yBlock = 39;
        g.w = quick ? 24 : 48; g.h = g.w; g.stepX = 4; g.stepZ = 4; g.scale = 4;
        Case c{"1.21.5 large_biomes scale4", findVersionByLabel("1.21.5"), 42, WG_LARGE, g};
        checkCase(ocl, wlut, c, 1);
    }
    {
        Grid g;
        g.originX = -30000000; g.originZ = 29999000; g.yBlock = 39; // unaligned too
        g.w = quick ? 16 : 32; g.h = g.w; g.stepX = 4; g.stepZ = 4; g.scale = 4;
        Case c{"1.21.3 scale4 far (-30M,+30M) unaligned", findVersionByLabel("1.21.3"), -9223372036854775807LL, WG_DEFAULT, g};
        // originX is a multiple of 4 (30000000), so genAreaAtY origin is aligned
        checkCase(ocl, wlut, c, 1);
    }
    {
        Grid g;
        g.originX = -1234; g.originZ = 5678; g.yBlock = 39;
        g.w = quick ? 8 : 16; g.h = g.w; g.stepX = 16; g.stepZ = 16; g.scale = 1;
        Case c{"1.21.3 multiFarm far chunks (-77,355)", findVersionByLabel("1.21.3"), 42, WG_DEFAULT, g};
        checkCase(ocl, wlut, c, 1);
    }

    std::printf("\n=== Parity: ring coarse ranking grid (BiomeMap::genAreaAtY scale clamp) ===\n");
    {
        // NOTE: BiomeMap::genAreaAtY only accepts scales {1,4,16,64} and coerces
        // any other requested scale (the ring passes rankingGridScale results
        // 128..4096) to 4. To compare against the real CPU path we step by the
        // *effective* scale and pass the original requested scale in the sample
        // coordinate formula: originX is still x0*gs, so e.g. gs=256, step=4
        // samples floorDiv(originX,4)+i exactly like genAreaAtY(256, originX,...).
        struct GsCase { int gs; int w; };
        const GsCase gs[] = { {16, quick ? 16 : 32}, {64, quick ? 16 : 32},
                              {256, quick ? 8 : 16}, {4096, quick ? 4 : 8} };
        for (const auto& gc : gs) {
            const int eff = (gc.gs == 1 || gc.gs == 4 || gc.gs == 16 || gc.gs == 64) ? gc.gs : 4;
            Grid g;
            g.originX = -gc.w / 2 * gc.gs;
            g.originZ = -gc.w / 2 * gc.gs;
            g.yBlock = 39;
            g.w = gc.w; g.h = gc.w;
            g.stepX = eff; g.stepZ = eff; g.scale = gc.gs;
            std::string label = "1.21.3 ring gs=" + std::to_string(gc.gs) +
                                " (eff " + std::to_string(eff) + ")";
            Case c{label.c_str(), findVersionByLabel("1.21.3"), 42, WG_DEFAULT, g};
            checkCase(ocl, wlut, c, 1);
        }
        // More coarse samples across seeds/versions/coordinates; the cubiomes
        // genBiomeNoise3D(scale>4) path passes a sequential previous-biome hint
        // (`dat`) whereas the GPU uses alt=0 per point (dat=NULL semantics).
        // These cases check that dropping the hint keeps results identical.
        for (int gs : {16, 64, 4096}) {
            const int eff = (gs == 1 || gs == 4 || gs == 16 || gs == 64) ? gs : 4;
            for (int vId : { findVersionByLabel("1.18.2"), findVersionByLabel("26.3") }) {
                Grid g;
                g.originX = 8192; g.originZ = -12288; g.yBlock = 39;
                g.w = quick ? 8 : 24; g.h = g.w; g.stepX = eff; g.stepZ = eff; g.scale = gs;
                std::string label = std::string(BiomeMap::labelForVersionId(vId)) +
                                    " ring gs=" + std::to_string(gs) +
                                    " (eff " + std::to_string(eff) + ") seed 12345";
                Case c{label.c_str(), vId, 12345, WG_DEFAULT, g};
                checkCase(ocl, wlut, c, 1);
            }
        }
    }
}

static void runBenchmarks(Ocl& ocl, const std::vector<double>& wlut)
{
    std::printf("\n=== Benchmarks (1.21.3, seed 42, default worldgen) ===\n");
    GpuData d;
    std::string err;
    const int vid = findVersionByLabel("1.21.3");
    if (!buildGpuData(vid, 42, WG_DEFAULT, d, err)) {
        std::printf("bench buildGpuData failed: %s\n", err.c_str());
        return;
    }
    // init/upload cost
    {
        double t0 = nowMs();
        GpuData tmp;
        for (int i = 0; i < 10; ++i) buildGpuData(vid, 42, WG_DEFAULT, tmp, err);
        const double ms = (nowMs() - t0) / 10.0;
        std::printf("[init] buildGpuData (cubiomes setup+seed+flatten): %.2f ms/seed\n", ms);
    }

    // A. ring strict 1:4 weighted area, Y=39
    {
        Grid g;
        g.originX = -4096; g.originZ = -4096; g.yBlock = 39;
        g.w = 512; g.h = 512; g.stepX = 4; g.stepZ = 4; g.scale = 4;
        CpuRef cpu;
        std::vector<double> wl = wlut;
        const bool cr = cpuReference(vid, 42, WG_DEFAULT, g, wl, cpu);
        RunResult gpu;
        const bool gr = runGpu(ocl, d, wlut, g, 5, gpu);
        std::printf("[bench scale4] n=%zu | CPU genAreaAtY(4) %.1f ms (%s) | GPU kernel %.2f ms + read %.2f ms + upload %.2f ms | GPU/CPU x%.2f\n",
                    static_cast<size_t>(g.w) * static_cast<size_t>(g.h), cpu.ms, cr ? "ok" : "FAIL", gpu.kernelMs, gpu.readMs, gpu.uploadMs,
                    gpu.kernelMs > 0 ? cpu.ms / gpu.kernelMs : 0.0);
        if (gr && cr) {
            size_t bad = 0;
            for (size_t i = 0; i < gpu.biome.size(); ++i) bad += gpu.biome[i] != cpu.biome[i];
            std::printf("              parity mismatches=%zu\n", bad);
        }
    }

    // B. multi-farm chunkWeight grid, Y=-63, scale 1 voronoi, 16-block stride
    {
        Grid g;
        g.originX = -16 * 256 + 8; g.originZ = -16 * 256 + 8; g.yBlock = -63;
        g.w = 512; g.h = 512; g.stepX = 16; g.stepZ = 16; g.scale = 1;
        CpuRef cpu;
        const bool cr = cpuReference(vid, 42, WG_DEFAULT, g, wlut, cpu);
        RunResult gpu;
        const bool gr = runGpu(ocl, d, wlut, g, 5, gpu);
        std::printf("[bench mf]     n=%zu chunks | CPU pointwise biomeAtY  %.1f ms (%s) | GPU kernel %.2f ms + read %.2f ms + upload %.2f ms | GPU/CPU x%.2f\n",
                    static_cast<size_t>(g.w) * static_cast<size_t>(g.h), cpu.ms, cr ? "ok" : "FAIL", gpu.kernelMs, gpu.readMs, gpu.uploadMs,
                    gpu.kernelMs > 0 ? cpu.ms / gpu.kernelMs : 0.0);
        if (gr && cr) {
            size_t bad = 0;
            for (size_t i = 0; i < gpu.biome.size(); ++i) bad += gpu.biome[i] != cpu.biome[i];
            std::printf("              parity mismatches=%zu\n", bad);
        }
    }

    // C. ring coarse ranking grid: requested gs=256 is coerced to 4 by
    // BiomeMap::genAreaAtY (BiomeMap.cpp:397), so the real CPU grid is a dense
    // 1:4 patch starting at originX. Step by the effective scale for a drop-in
    // parity comparison.
    {
        Grid g;
        g.originX = -128 * 256; g.originZ = -128 * 256; g.yBlock = 39;
        g.w = 512; g.h = 512; g.stepX = 4; g.stepZ = 4; g.scale = 256;
        CpuRef cpu;
        const bool cr = cpuReference(vid, 42, WG_DEFAULT, g, wlut, cpu);
        RunResult gpu;
        const bool gr = runGpu(ocl, d, wlut, g, 5, gpu);
        std::printf("[bench coarse] n=%zu requested gs=256 (effective 4) | CPU genAreaAtY(256) %.1f ms (%s) | GPU kernel %.2f ms + read %.2f ms + upload %.2f ms | GPU/CPU x%.2f\n",
                    static_cast<size_t>(g.w) * static_cast<size_t>(g.h), cpu.ms, cr ? "ok" : "FAIL", gpu.kernelMs, gpu.readMs, gpu.uploadMs,
                    gpu.kernelMs > 0 ? cpu.ms / gpu.kernelMs : 0.0);
        if (gr && cr) {
            size_t bad = 0;
            for (size_t i = 0; i < gpu.biome.size(); ++i) bad += gpu.biome[i] != cpu.biome[i];
            std::printf("              parity mismatches=%zu\n", bad);
        }
    }

    // D. large multi-farm grid (1,048,576 chunks, 1024x1024): realistic
    // fast-full-map weight-grid size; CPU is the production pointwise callback.
    {
        Grid g;
        g.originX = -16 * 512 + 8; g.originZ = -16 * 512 + 8; g.yBlock = -63;
        g.w = 1024; g.h = 1024; g.stepX = 16; g.stepZ = 16; g.scale = 1;
        CpuRef cpu;
        const bool cr = cpuReference(vid, 42, WG_DEFAULT, g, wlut, cpu);
        RunResult gpu;
        const bool gr = runGpu(ocl, d, wlut, g, 5, gpu);
        std::printf("[bench mf-1M] n=%zu chunks | CPU pointwise biomeAtY %.1f ms (%s) | GPU kernel %.2f ms + read %.2f ms + upload %.2f ms | GPU/CPU x%.2f\n",
                    static_cast<size_t>(g.w) * static_cast<size_t>(g.h), cpu.ms, cr ? "ok" : "FAIL",
                    gpu.kernelMs, gpu.readMs, gpu.uploadMs,
                    gpu.kernelMs > 0 ? cpu.ms / gpu.kernelMs : 0.0);
        if (gr && cr) {
            size_t bad = 0;
            for (size_t i = 0; i < gpu.biome.size(); ++i) bad += gpu.biome[i] != cpu.biome[i];
            std::printf("              parity mismatches=%zu\n", bad);
        }
    }

    // E. full-map ring weight-grid size (916x916 cells, as logged by the app).
    {
        Grid g;
        g.originX = -1832; g.originZ = -1832; g.yBlock = 39;
        g.w = 916; g.h = 916; g.stepX = 4; g.stepZ = 4; g.scale = 4;
        CpuRef cpu;
        const bool cr = cpuReference(vid, 42, WG_DEFAULT, g, wlut, cpu);
        RunResult gpu;
        const bool gr = runGpu(ocl, d, wlut, g, 5, gpu);
        std::printf("[bench ring-916] n=%zu cells | CPU genAreaAtY(4) %.1f ms (%s) | GPU kernel %.2f ms + read %.2f ms + upload %.2f ms | GPU/CPU x%.2f\n",
                    static_cast<size_t>(g.w) * static_cast<size_t>(g.h), cpu.ms, cr ? "ok" : "FAIL",
                    gpu.kernelMs, gpu.readMs, gpu.uploadMs,
                    gpu.kernelMs > 0 ? cpu.ms / gpu.kernelMs : 0.0);
        if (gr && cr) {
            size_t bad = 0;
            for (size_t i = 0; i < gpu.biome.size(); ++i) bad += gpu.biome[i] != cpu.biome[i];
            std::printf("              parity mismatches=%zu\n", bad);
        }
    }
}

static int floorDiv(int v, int s);

// Empirically confirm the BiomeMap::genAreaAtY scale clamp that the ring's
// coarse weight grid hits (see docs/research/gpu_biome_weight_feasibility_*.md).
static void printClampFinding()
{
    BiomeMap map;
    if (!map.init(findVersionByLabel("1.21.3"), 42, WG_DEFAULT)) return;
    std::vector<int> a, b;
    const int ox = -32768, oz = -32768, w = 16, h = 16;
    const bool okA = map.genAreaAtY(256, ox, 39, oz, w, h, a);
    const bool okB = map.genAreaAtY(4, ox, 39, oz, w, h, b);
    const bool same = okA && okB && a == b;
    std::printf("\n[clamp] BiomeMap::genAreaAtY(256, origin=(-32768,-32768), 16x16) == "
                "genAreaAtY(4, same origin, 16x16): %s\n",
                same ? "YES (scale silently coerced to 4)" : "NO");
    std::printf("        actual sampled block x for requested gs=256: %d..%d, i.e. a dense 1:4 patch "
                "(not a 256-block grid)\n",
                floorDiv(ox, 4) * 4, floorDiv(ox, 4) * 4 + 4 * (w - 1));
}

// ---------------------------------------------------------------------------
// diagnostic mode: locate the first mismatch of a known-failing grid and dump
// every intermediate climate value from both GPU and cubiomes CPU.
// ---------------------------------------------------------------------------
static int floorDiv(int v, int s)
{
    return v >= 0 ? v / s : -((-v + s - 1) / s);
}

static bool runDebugPoint(Ocl& ocl, const GpuData& d, int x, int y, int z, int skipShift,
                          double dbg[20], int& id)
{
    if (!ocl.kDebug) return false;
    cl_mem mOutD = ocl.makeBuf(CL_MEM_WRITE_ONLY, 20 * sizeof(double), nullptr);
    cl_mem mOutI = ocl.makeBuf(CL_MEM_WRITE_ONLY, sizeof(cl_int), nullptr);
    cl_mem mOct = ocl.makeBuf(CL_MEM_READ_ONLY, d.octData.size() * sizeof(double), d.octData.data());
    cl_mem mPerm = ocl.makeBuf(CL_MEM_READ_ONLY, d.perm.size(), d.perm.data());
    cl_mem mH2 = ocl.makeBuf(CL_MEM_READ_ONLY, d.permH2.size(), d.permH2.data());
    cl_mem mOs = ocl.makeBuf(CL_MEM_READ_ONLY, d.octStart.size() * sizeof(int32_t), d.octStart.data());
    cl_mem mOc = ocl.makeBuf(CL_MEM_READ_ONLY, d.octCount.size() * sizeof(int32_t), d.octCount.data());
    cl_mem mAmp = ocl.makeBuf(CL_MEM_READ_ONLY, d.noiseAmp.size() * sizeof(double), d.noiseAmp.data());
    cl_mem mSl = ocl.makeBuf(CL_MEM_READ_ONLY, d.splLoc.size() * sizeof(float), d.splLoc.data());
    cl_mem mSd = ocl.makeBuf(CL_MEM_READ_ONLY, d.splDer.size() * sizeof(float), d.splDer.data());
    cl_mem mSm = ocl.makeBuf(CL_MEM_READ_ONLY, d.splMeta.size() * sizeof(int32_t), d.splMeta.data());
    cl_mem mBs = ocl.makeBuf(CL_MEM_READ_ONLY, d.btSteps.size() * sizeof(uint32_t), d.btSteps.data());
    cl_mem mBp = ocl.makeBuf(CL_MEM_READ_ONLY, d.btParam.size() * sizeof(int32_t), d.btParam.data());
    cl_mem mBn = ocl.makeBuf(CL_MEM_READ_ONLY, d.btNodes.size() * sizeof(uint64_t), d.btNodes.data());
    std::vector<cl_mem> mems = {mOutD, mOutI, mOct, mPerm, mH2, mOs, mOc, mAmp, mSl, mSd, mSm,
                                mBs, mBp, mBn};
    cl_uint ai = 0;
    auto setMem = [&](cl_mem m) {
        return ocl.api.pfnSetKernelArg(ocl.kDebug, ai++, sizeof(cl_mem), &m) == CL_SUCCESS;
    };
    auto setSc = [&](const auto& v) {
        return ocl.api.pfnSetKernelArg(ocl.kDebug, ai++, sizeof(v), &v) == CL_SUCCESS;
    };
    bool ok = true;
    ok &= setMem(mOutD);
    ok &= setMem(mOutI);
    ok &= setMem(mOct);
    ok &= setMem(mPerm);
    ok &= setMem(mH2);
    ok &= setMem(mOs);
    ok &= setMem(mOc);
    ok &= setMem(mAmp);
    ok &= setMem(mSl);
    ok &= setMem(mSd);
    ok &= setMem(mSm);
    ok &= setMem(mBs);
    ok &= setMem(mBp);
    ok &= setMem(mBn);
    const cl_int btLen = d.btLen, btOrder = d.btOrder, btPlus1 = d.btPlus1;
    const cl_int splRoot = d.splRoot;
    const cl_int xx = x, yy = y, zz = z, ss = skipShift;
    ok &= setSc(btLen);
    ok &= setSc(btOrder);
    ok &= setSc(btPlus1);
    ok &= setSc(splRoot);
    ok &= setSc(xx);
    ok &= setSc(yy);
    ok &= setSc(zz);
    ok &= setSc(ss);
    if (!ok) return false;
    size_t g = 1, l = 1;
    cl_int rc = ocl.api.pfnEnqueueNDRangeKernel(ocl.q, ocl.kDebug, 1, nullptr, &g, &l, 0, nullptr, nullptr);
    if (rc == CL_SUCCESS) rc = ocl.api.pfnFinish(ocl.q);
    if (rc == CL_SUCCESS)
        rc = ocl.api.pfnEnqueueReadBuffer(ocl.q, mOutD, CL_TRUE, 0, 20 * sizeof(double), dbg, 0, nullptr, nullptr);
    if (rc == CL_SUCCESS)
        rc = ocl.api.pfnEnqueueReadBuffer(ocl.q, mOutI, CL_TRUE, 0, sizeof(cl_int), &id, 0, nullptr, nullptr);
    if (rc == CL_SUCCESS) rc = ocl.api.pfnFinish(ocl.q);
    for (cl_mem m : mems) ocl.api.pfnReleaseMemObject(m);
    return rc == CL_SUCCESS;
}

static void debugCase(Ocl& ocl)
{
    // Known mismatch: 1.21.3 / seed 42 / scale 4 / origin -2048 / Y=39
    const int vid = findVersionByLabel("1.21.3");
    const int64_t seed = 42;
    GpuData d;
    std::string err;
    if (!buildGpuData(vid, seed, WG_DEFAULT, d, err)) {
        std::printf("debug buildGpuData: %s\n", err.c_str());
        return;
    }
    Grid g;
    g.originX = -2048; g.originZ = -2048; g.yBlock = 39;
    g.w = 24; g.h = 24; g.stepX = 4; g.stepZ = 4; g.scale = 4;
    std::vector<double> wl(256, 1.0);
    for (int id = 0; id < 256; ++id) wl[id] = spawnWeight(id, Platform::Java);
    RunResult gpu;
    runGpu(ocl, d, wl, g, 1, gpu);
    CpuRef cpu;
    cpuReference(vid, seed, WG_DEFAULT, g, wl, cpu);
    int bx = 0, bz = 0;
    size_t badIdx = SIZE_MAX;
    for (size_t i = 0; i < gpu.biome.size(); ++i) {
        if (gpu.biome[i] != cpu.biome[i]) {
            badIdx = i;
            bx = g.originX + static_cast<int>(i % g.w) * g.stepX;
            bz = g.originZ + static_cast<int>(i / g.w) * g.stepZ;
            break;
        }
    }
    if (badIdx == SIZE_MAX) {
        std::printf("debug: no mismatch in this grid\n");
        return;
    }
    const int x4 = floorDiv(bx, 4), y4 = floorDiv(g.yBlock, 4), z4 = floorDiv(bz, 4);
    std::printf("\n[debug] first mismatch: block=(%d,%d) y=%d -> 1:4 (%d,%d,%d) cpu=%d gpu=%d\n",
                bx, bz, g.yBlock, x4, y4, z4, cpu.biome[badIdx], gpu.biome[badIdx]);
    double gd[20] = {};
    int gid = -1;
    if (!runDebugPoint(ocl, d, x4, y4, z4, 0, gd, gid)) {
        std::printf("debug kernel failed\n");
        return;
    }

    // CPU cubiomes reference, mirroring sampleBiomeNoise + the exposed helpers.
    Generator gen;
    std::memset(&gen, 0, sizeof(gen));
    setupGenerator(&gen, MC_1_21_3, 0);
    applySeed(&gen, DIM_OVERWORLD, static_cast<uint64_t>(seed));
    const BiomeNoise& bn = gen.bn;
    int64_t np[6] = {};
    const int cid = sampleBiomeNoise(&bn, np, x4, y4, z4, 0, 0);
    double px = x4, pz = z4;
    const double shx = sampleDoublePerlin(&bn.climate[NP_SHIFT], x4, 0, z4);
    const double shz = sampleDoublePerlin(&bn.climate[NP_SHIFT], z4, x4, 0);
    px += shx * 4.0;
    pz += shz * 4.0;
    const float c = (float)sampleDoublePerlin(&bn.climate[NP_CONTINENTALNESS], px, 0, pz);
    const float e = (float)sampleDoublePerlin(&bn.climate[NP_EROSION], px, 0, pz);
    const float w = (float)sampleDoublePerlin(&bn.climate[NP_WEIRDNESS], px, 0, pz);
    const float pv = -(std::fabs(std::fabs(w) - 0.6666667F) - 0.33333334F) * 3.0F;
    const float np_param[4] = { c, e, pv, w };
    const float spl = getSpline(bn.sp, np_param);
    const double off = static_cast<double>(spl + 0.015F);
    const double dd = 1.0 - (y4 * 4) / 128.0 - 83.0 / 160.0 + off;
    const float t = (float)sampleDoublePerlin(&bn.climate[NP_TEMPERATURE], px, 0, pz);
    const float h = (float)sampleDoublePerlin(&bn.climate[NP_HUMIDITY], px, 0, pz);
    const double cnp[6] = { (double)(int64_t)(10000.0F * t), (double)(int64_t)(10000.0F * h),
                            (double)(int64_t)(10000.0F * c), (double)(int64_t)(10000.0F * e),
                            (double)(int64_t)(10000.0F * dd), (double)(int64_t)(10000.0F * w) };
    const double cvals[20] = { cnp[0], cnp[1], cnp[2], cnp[3], cnp[4], cnp[5], px, pz, off, dd,
                               (double)c, (double)e, (double)w, (double)t, (double)h,
                               shx, shz, (double)spl, (double)x4, (double)z4 };
    static const char* names[20] = { "np0", "np1", "np2", "np3", "np4", "np5", "px", "pz",
                                     "off", "d", "c", "e", "w", "t", "h", "shx", "shz",
                                     "spline", "x4", "z4" };
    std::printf("       cpu id=%d  gpu id=%d  climateToBiome(cpu np)=%d\n", cid, gid,
                climateToBiome(MC_1_21_3, reinterpret_cast<const uint64_t*>(np), nullptr));
    for (int i = 0; i < 6; ++i) {
        if (np[i] != static_cast<int64_t>(cnp[i]))
            std::printf("       cubiomes np[%d]=%lld vs cnpu=%.17g\n", i, (long long)np[i], cnp[i]);
    }
    // --- extra isolation: no-shift reference and sampleNoiseParameters ---------
    {
        int64_t npNS[6] = {};
        const int idNS = sampleBiomeNoise(&bn, npNS, x4, y4, z4, 0, SAMPLE_NO_SHIFT);
        float sp[4] = {};
        sampleNoiseParameters(&bn, x4, z4, sp);
        float c0 = (float)sampleDoublePerlin(&bn.climate[NP_CONTINENTALNESS], x4, 0, z4);
        float e0 = (float)sampleDoublePerlin(&bn.climate[NP_EROSION], x4, 0, z4);
        float w0 = (float)sampleDoublePerlin(&bn.climate[NP_WEIRDNESS], x4, 0, z4);
        float pv0 = -(std::fabs(std::fabs(w0) - 0.6666667F) - 0.33333334F) * 3.0F;
        float p0[4] = { c0, e0, pv0, w0 };
        float spl0 = getSpline(bn.sp, p0);
        double off0 = static_cast<double>(spl0 + 0.015F);
        double dd0 = 1.0 - (y4 * 4) / 128.0 - 83.0 / 160.0 + off0;
        float t0 = (float)sampleDoublePerlin(&bn.climate[NP_TEMPERATURE], x4, 0, z4);
        float h0 = (float)sampleDoublePerlin(&bn.climate[NP_HUMIDITY], x4, 0, z4);
        int64_t npNS2[6] = { (int64_t)(10000.0F * t0), (int64_t)(10000.0F * h0),
                             (int64_t)(10000.0F * c0), (int64_t)(10000.0F * e0),
                             (int64_t)(10000.0F * dd0), (int64_t)(10000.0F * w0) };
        std::printf("       noShift cubiomes id=%d np=[%lld,%lld,%lld,%lld,%lld,%lld]\n", idNS,
                    (long long)npNS[0], (long long)npNS[1], (long long)npNS[2],
                    (long long)npNS[3], (long long)npNS[4], (long long)npNS[5]);
        std::printf("       noShift recompute  np=[%lld,%lld,%lld,%lld,%lld,%lld]\n",
                    (long long)npNS2[0], (long long)npNS2[1], (long long)npNS2[2],
                    (long long)npNS2[3], (long long)npNS2[4], (long long)npNS2[5]);
        std::printf("       sampleNoiseParameters c/e/pv/w = %.9g %.9g %.9g %.9g | recompute %.9g %.9g %.9g %.9g\n",
                    sp[0], sp[1], sp[2], sp[3], c, e, pv, w);
        std::printf("       shift cpu: shx=%.17g shz=%.17g px=%.17g pz=%.17g\n", shx, shz, px, pz);
        // What shift would the cubiomes output imply? probe a couple of alternatives.
        double pxA = x4 + shx * 4.0, pzA = z4 + shz * 4.0;
        float cA = (float)sampleDoublePerlin(&bn.climate[NP_CONTINENTALNESS], pxA, 0, pzA);
        std::printf("       c(shx,shz)=%.9g  c(cubiomes np2/10000)=%.9g\n", cA,
                    (double)np[2] / 10000.0);
    }
    for (int i = 0; i < 20; ++i) {
        const bool eq = std::memcmp(&cvals[i], &gd[i], sizeof(double)) == 0;
        if (!eq)
            std::printf("       DIFF %-6s cpu=%.17g  gpu=%.17g\n", names[i], cvals[i], gd[i]);
    }
    std::printf("       (only differing intermediates are listed)\n");
}

int main(int argc, char** argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    bool quick = false, noBench = false, debugMode = false;
    std::string kernelPath = "tools/biome_gpu/biome_gpu_kernel.cl";
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--quick") quick = true;
        else if (a == "--no-bench") noBench = true;
        else if (a == "--debug") debugMode = true;
        else if (a == "--kernel" && i + 1 < argc) kernelPath = argv[++i];
        else if (a == "--help") {
            std::printf("usage: biome_gpu_probe [--quick] [--no-bench] [--debug] [--kernel PATH]\n");
            return 0;
        }
    }

    std::printf("=== SlimeFinder GPU biome-weight feasibility probe ===\n");
    std::printf("CPU logical threads: %u\n", std::thread::hardware_concurrency());
    printVersionTable();

    Ocl ocl;
    std::string err;
    const double tInit0 = nowMs();
    if (!ocl.init(kernelPath, err)) {
        std::printf("[FATAL] OpenCL init failed:\n%s\n", err.c_str());
        return 2;
    }
    const double initMs = nowMs() - tInit0;
    std::printf("\nGPU: %s | vendor=%s | %s | CUs=%u clock=%uMHz maxWG=%zu | global=%.1fGiB maxAlloc=%.1fGiB | fp64=yes\n",
                ocl.devName.c_str(), ocl.devVendor.c_str(), ocl.devVersion.c_str(), ocl.cu,
                ocl.clockMhz, ocl.maxWg, ocl.globalBytes / 1073741824.0,
                ocl.maxAlloc / 1073741824.0);
    std::printf("[init] OpenCL module load + kernel build: %.0f ms (one-time per process)\n", initMs);

    // spawn weight table indexed by biome id: the same doubles the CPU uses.
    std::vector<double> wlut(256, 1.0);
    for (int id = 0; id < 256; ++id) wlut[static_cast<size_t>(id)] = spawnWeight(id, Platform::Java);
    std::printf("weightLut[1]=%.17g weightLut[7]=%.17g weightLut[6]=%.17g weightLut[14]=%.17g\n",
                wlut[1], wlut[7], wlut[6], wlut[14]);

    if (debugMode) {
        debugCase(ocl);
        ocl.shutdown();
        return 0;
    }

    printClampFinding();

    if (!quick && !noBench) runParitySuite(ocl, wlut, false);
    else runParitySuite(ocl, wlut, true);

    if (!noBench) runBenchmarks(ocl, wlut);

    std::printf("\n=== %s (failures=%d) ===\n", gFail == 0 ? "PASS" : "FAIL", gFail);
    ocl.shutdown();
    return gFail == 0 ? 0 : 1;
}
