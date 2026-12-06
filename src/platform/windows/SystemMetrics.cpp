#include "platform/windows/SystemMetrics.h"

#ifdef _WIN32
#include <windows.h>
#include <pdh.h>
#include <pdhmsg.h>

#include <algorithm>
#include <cstdint>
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
    // ---- CPU：全系统占用率（GetSystemTimes；kernel 含 idle） ----
    FILETIME idleFt{}, kernelFt{}, userFt{};
    if (GetSystemTimes(&idleFt, &kernelFt, &userFt)) {
        const std::uint64_t idle = fileTimeToU64(idleFt);
        const std::uint64_t kernel = fileTimeToU64(kernelFt);
        const std::uint64_t user = fileTimeToU64(userFt);
        if (m_cpuValid && kernel >= m_prevKernel && user >= m_prevUser && idle >= m_prevIdle) {
            const std::uint64_t dKernel = kernel - m_prevKernel;
            const std::uint64_t dUser = user - m_prevUser;
            const std::uint64_t dIdle = idle - m_prevIdle;
            const std::uint64_t total = dKernel + dUser;
            if (total > 0) {
                const double busy = static_cast<double>(total > dIdle ? total - dIdle : 0);
                out.cpuPercent = std::clamp(busy * 100.0 / static_cast<double>(total), 0.0, 100.0);
            }
        }
        m_prevIdle = idle;
        m_prevKernel = kernel;
        m_prevUser = user;
        m_cpuValid = true;
    }

    // ---- RAM：物理内存占用率 ----
    MEMORYSTATUSEX mem{};
    mem.dwLength = sizeof(MEMORYSTATUSEX);
    if (GlobalMemoryStatusEx(&mem)) {
        out.ramPercent = std::clamp(static_cast<double>(mem.dwMemoryLoad), 0.0, 100.0);
        out.ramTotalMB = static_cast<double>(mem.ullTotalPhys) / (1024.0 * 1024.0);
        out.ramUsedMB = static_cast<double>(mem.ullTotalPhys - mem.ullAvailPhys) / (1024.0 * 1024.0);
    }

    // ---- GPU：汇总所有 GPU Engine 的 Utilization Percentage ----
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
                    double total = 0.0;
                    for (DWORD i = 0; i < count; ++i) {
                        const DWORD status = items[i].FmtValue.CStatus;
                        if (status == PDH_CSTATUS_VALID_DATA || status == PDH_CSTATUS_NEW_DATA) {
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
