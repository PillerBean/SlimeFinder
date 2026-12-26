// biome_ocl_info.cpp - enumerate OpenCL devices and print the capabilities that
// matter for a GPU biome-weight kernel (fp64, OpenCL C version, limits).
// Standalone; only depends on src/gpu/ClApi.{h,cpp} and the bundled CL headers.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "gpu/ClApi.h"

#include <cstdio>
#include <string>
#include <vector>

static std::string devStr(const slimegpu::ClApi& api, cl_device_id d, cl_device_info p)
{
    size_t n = 0;
    if (api.pfnGetDeviceInfo(d, p, 0, nullptr, &n) != CL_SUCCESS || n == 0) return {};
    std::string s(n, '\0');
    if (api.pfnGetDeviceInfo(d, p, n, s.data(), nullptr) != CL_SUCCESS) return {};
    while (!s.empty() && s.back() == '\0') s.pop_back();
    return s;
}

template <typename T>
static bool devVal(const slimegpu::ClApi& api, cl_device_id d, cl_device_info p, T& out)
{
    size_t n = 0;
    if (api.pfnGetDeviceInfo(d, p, sizeof(T), &out, &n) != CL_SUCCESS) return false;
    return n == sizeof(T);
}

int main()
{
    slimegpu::ClApi api;
    std::vector<std::string> mods;
    slimegpu::collectCandidateModules(mods);
    std::printf("candidate OpenCL modules: %zu\n", mods.size());
    const char* loadPath = nullptr;
    for (const auto& m : mods) {
        if (!api.openModule(m)) continue;
        cl_uint np = 0;
        if (api.pfnGetPlatformIDs(0, nullptr, &np) == CL_SUCCESS && np > 0) {
            loadPath = m.c_str();
            break;
        }
        api.closeModule();
    }
    if (!loadPath) {
        std::printf("FAIL: no OpenCL platform\n");
        return 1;
    }
    std::printf("loaded: %s\n", loadPath);

    cl_uint np = 0;
    api.pfnGetPlatformIDs(0, nullptr, &np);
    std::vector<cl_platform_id> plats(np);
    api.pfnGetPlatformIDs(np, plats.data(), nullptr);
    for (cl_uint pi = 0; pi < np; ++pi) {
        auto platStr = [&](cl_platform_info p) {
            size_t n = 0;
            if (api.pfnGetPlatformInfo(plats[pi], p, 0, nullptr, &n) != CL_SUCCESS || !n) return std::string();
            std::string s(n, '\0');
            api.pfnGetPlatformInfo(plats[pi], p, n, s.data(), nullptr);
            while (!s.empty() && s.back() == '\0') s.pop_back();
            return s;
        };
        std::printf("\nplatform[%u] %s | vendor=%s | version=%s\n", pi,
                    platStr(CL_PLATFORM_NAME).c_str(), platStr(CL_PLATFORM_VENDOR).c_str(),
                    platStr(CL_PLATFORM_VERSION).c_str());
        for (int kind = 0; kind < 2; ++kind) {
            const cl_device_type kt = kind == 0 ? CL_DEVICE_TYPE_GPU : CL_DEVICE_TYPE_CPU;
            cl_uint nd = 0;
            if (api.pfnGetDeviceIDs(plats[pi], kt, 0, nullptr, &nd) != CL_SUCCESS) continue;
            std::vector<cl_device_id> devs(nd);
            if (nd && api.pfnGetDeviceIDs(plats[pi], kt, nd, devs.data(), nullptr) != CL_SUCCESS) continue;
            for (cl_uint di = 0; di < nd; ++di) {
                cl_device_id d = devs[di];
                std::string name = devStr(api, d, CL_DEVICE_NAME);
                std::string ver = devStr(api, d, CL_DEVICE_VERSION);
                std::string cver = devStr(api, d, CL_DEVICE_OPENCL_C_VERSION);
                std::string ext = devStr(api, d, CL_DEVICE_EXTENSIONS);
                std::string drv = devStr(api, d, CL_DRIVER_VERSION);
                cl_bool avail = 0;
                devVal(api, d, CL_DEVICE_AVAILABLE, avail);
                cl_ulong global = 0, maxAlloc = 0;
                cl_uint cu = 0, clock = 0, maxWg = 0;
                cl_ulong fpcfg = 0;
                cl_bool fp64 = 0;
                devVal(api, d, CL_DEVICE_GLOBAL_MEM_SIZE, global);
                devVal(api, d, CL_DEVICE_MAX_MEM_ALLOC_SIZE, maxAlloc);
                devVal(api, d, CL_DEVICE_MAX_COMPUTE_UNITS, cu);
                devVal(api, d, CL_DEVICE_MAX_CLOCK_FREQUENCY, clock);
                devVal(api, d, CL_DEVICE_MAX_WORK_GROUP_SIZE, maxWg);
                devVal(api, d, CL_DEVICE_DOUBLE_FP_CONFIG, fpcfg);
                devVal(api, d, CL_DEVICE_PREFERRED_VECTOR_WIDTH_DOUBLE, fp64);
                const bool hasFp64 = ext.find("cl_khr_fp64") != std::string::npos;
                std::printf("  %s[%u] %s\n", kind == 0 ? "GPU" : "CPU", di, name.c_str());
                std::printf("      available=%d | version=%s | OpenCL C=%s | driver=%s\n",
                            (int)avail, ver.c_str(), cver.c_str(), drv.c_str());
                std::printf("      computeUnits=%u clock=%uMHz maxWG=%u | global=%.1f GiB maxAlloc=%.1f GiB\n",
                            cu, clock, maxWg, (double)global / 1073741824.0,
                            (double)maxAlloc / 1073741824.0);
                std::printf("      cl_khr_fp64=%d | DOUBLE_FP_CONFIG=0x%llx | prefVecWidthDouble=%llu\n",
                            (int)hasFp64, (unsigned long long)fpcfg,
                            (unsigned long long)fp64);
                std::printf("      extensions=%s\n", ext.c_str());
            }
        }
    }
    api.closeModule();
    return 0;
}
