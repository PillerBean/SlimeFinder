#include "platform/windows/SystemMetrics.h"

#ifdef _WIN32
#include <windows.h>
#include <pdh.h>
#include <pdhmsg.h>

#include <algorithm>
#include <cstdint>
#include <cwchar>
#include <string>
#include <vector>
#endif

namespace slime {
namespace {

#ifdef _WIN32
std::uint64_t fileTimeToU64(const FILETIME& ft)
{
    ULARGE_INTEGER li{};
    li.LowPart = ft.dwLowDateTime;
    li.HighPart = ft.dwHighDateTime;
    return li.QuadPart;
}
#endif

} // namespace

SystemMetrics::SystemMetrics()
{
#ifdef _WIN32
    PDH_HQUERY query = nullptr;
    if (PdhOpenQueryW(nullptr, 0, &query) == ERROR_SUCCESS) {
        PDH_HCOUNTER counter = nullptr;
        // 英文计数器名在本地化 Windows 上也可用；GPU Engine 由 WDDM 提供。
        const PDH_STATUS st = PdhAddEnglishCounterW(
            query, L"\\GPU Engine(*)\\Utilization Percentage", 0, &counter);
        if (st == ERROR_SUCCESS) {
            m_gpuQuery = query;
            m_gpuCounter = counter;
            m_gpuValid = true;
            PdhCollectQueryData(query); // 第一次采样作为基线
        } else {
            PdhCloseQuery(query);
        }
    }
#endif
}

SystemMetrics::~SystemMetrics()
{
#ifdef _WIN32
    if (m_gpuQuery) {
        PdhCloseQuery(static_cast<PDH_HQUERY>(m_gpuQuery));
        m_gpuQuery = nullptr;
        m_gpuCounter = nullptr;
    }
#endif
}

ResourceUsage SystemMetrics::sample()
{
    ResourceUsage out;

#ifdef _WIN32
    // ---- CPU：本进程占用率（对齐任务管理器进程列的 % CPU） ----
    // GetSystemTimes 给出整机 CPU 容量（kernel 含 idle）；GetProcessTimes 给出本进程 kernel+user
    // 实际消耗。本进程 busy / 整机 total * 100 即任务管理器进程列口径；不再显示全系统占用
    // （全系统会把其它程序/AMD Software 的 CPU 一起算进「SlimeFinder 的 CPU」）。
    FILETIME idleFt{}, kernelFt{}, userFt{};
    FILETIME procCreationFt{}, procExitFt{}, procKernelFt{}, procUserFt{};
    if (GetSystemTimes(&idleFt, &kernelFt, &userFt)) {
        const std::uint64_t idle = fileTimeToU64(idleFt);
        const std::uint64_t kernel = fileTimeToU64(kernelFt);
        const std::uint64_t user = fileTimeToU64(userFt);
        const bool processTimesOk = GetProcessTimes(GetCurrentProcess(), &procCreationFt, &procExitFt,
                                                    &procKernelFt, &procUserFt) != 0;
        const std::uint64_t procKernel = processTimesOk ? fileTimeToU64(procKernelFt) : 0;
        const std::uint64_t procUser = processTimesOk ? fileTimeToU64(procUserFt) : 0;
        if (m_cpuValid && m_procCpuValid && processTimesOk && kernel >= m_prevKernel &&
            user >= m_prevUser && idle >= m_prevIdle && procKernel >= m_prevProcKernel &&
            procUser >= m_prevProcUser) {
            const std::uint64_t dKernel = kernel - m_prevKernel;
            const std::uint64_t dUser = user - m_prevUser;
            const std::uint64_t total = dKernel + dUser;
            if (total > 0) {
                const std::uint64_t procBusy = (procKernel - m_prevProcKernel) +
                                               (procUser - m_prevProcUser);
                out.cpuPercent =
                    std::clamp(static_cast<double>(procBusy) * 100.0 / static_cast<double>(total),
                               0.0, 100.0);
            }
        }
        m_prevIdle = idle;
        m_prevKernel = kernel;
        m_prevUser = user;
        m_cpuValid = true;
        if (processTimesOk) {
            m_prevProcKernel = procKernel;
            m_prevProcUser = procUser;
            m_procCpuValid = true;
        }
    }

    // ---- RAM：物理内存占用率 ----
    MEMORYSTATUSEX mem{};
    mem.dwLength = sizeof(MEMORYSTATUSEX);
    if (GlobalMemoryStatusEx(&mem)) {
        out.ramPercent = std::clamp(static_cast<double>(mem.dwMemoryLoad), 0.0, 100.0);
        out.ramTotalMB = static_cast<double>(mem.ullTotalPhys) / (1024.0 * 1024.0);
        out.ramUsedMB = static_cast<double>(mem.ullTotalPhys - mem.ullAvailPhys) / (1024.0 * 1024.0);
    }

    // ---- GPU：仅汇总本进程（pid_<当前进程>_）的 GPU Engine Utilization ----
    // 旧实现把 \GPU Engine(*)\Utilization Percentage 的所有实例相加，等于「全系统所有进程、
    // 所有引擎」的占用：AMD Software / 视频编解码 / 其它应用的 GPU 占用都会算进 SlimeFinder，
    // 导致显示值比任务管理器里 SlimeFinder 进程的 GPU 列高（任务管理器进程的 GPU 只看该 pid）。
    // 这里按实例名前缀 pid_<GetCurrentProcessId()>_ 精确过滤，与任务管理器进程列同口径；
    // 本进程没有 GPU 引擎实例时显示 0%（不再显示其它进程的占用）。
    if (m_gpuValid && m_gpuQuery && m_gpuCounter) {
        PDH_HQUERY query = static_cast<PDH_HQUERY>(m_gpuQuery);
        PDH_HCOUNTER counter = static_cast<PDH_HCOUNTER>(m_gpuCounter);
        if (PdhCollectQueryData(query) == ERROR_SUCCESS) {
            DWORD size = 0;
            DWORD count = 0;
            PDH_STATUS st = PdhGetFormattedCounterArrayW(
                counter, PDH_FMT_DOUBLE, &size, &count, nullptr);
            if (st == PDH_MORE_DATA && size > 0) {
                std::vector<unsigned char> buffer(size);
                auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buffer.data());
                st = PdhGetFormattedCounterArrayW(
                    counter, PDH_FMT_DOUBLE, &size, &count, items);
                if (st == ERROR_SUCCESS && count > 0) {
                    const std::wstring pidPrefix =
                        L"pid_" + std::to_wstring(GetCurrentProcessId()) + L"_";
                    double total = 0.0;
                    for (DWORD i = 0; i < count; ++i) {
                        const DWORD status = items[i].FmtValue.CStatus;
                        if (status == PDH_CSTATUS_VALID_DATA || status == PDH_CSTATUS_NEW_DATA) {
                            const wchar_t* name = items[i].szName;
                            if (!name ||
                                std::wcsncmp(name, pidPrefix.c_str(), pidPrefix.size()) != 0)
                                continue;
                            const double v = items[i].FmtValue.doubleValue;
                            if (v > 0.0) total += v;
                        }
                    }
                    out.gpuPercent = std::clamp(total, 0.0, 100.0);
                }
            }
        }
    }
#endif

    return out;
}

} // namespace slime
