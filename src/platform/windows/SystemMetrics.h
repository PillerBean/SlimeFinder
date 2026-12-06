#pragma once

#include <cstdint>

namespace slime {

struct ResourceUsage {
    double cpuPercent = -1.0; // -1 = 暂不可用
    double gpuPercent = -1.0; // -1 = 无 GPU 计数器/驱动不提供
    double ramPercent = -1.0;
    double ramUsedMB = 0.0;
    double ramTotalMB = 0.0;
};

// Windows 系统/进程资源采样器（CPU=全系统，GPU=GPU Engine 计数器汇总，RAM=物理内存占用）。
// 非 Windows 平台返回不可用值；所有采样必须在同一线程调用。
class SystemMetrics {
public:
    SystemMetrics();
    ~SystemMetrics();
    SystemMetrics(const SystemMetrics&) = delete;
    SystemMetrics& operator=(const SystemMetrics&) = delete;

    ResourceUsage sample();

private:
    std::uint64_t m_prevIdle = 0;
    std::uint64_t m_prevKernel = 0;
    std::uint64_t m_prevUser = 0;
    bool m_cpuValid = false;
    bool m_gpuValid = false;
    bool m_gpuFirstCollect = true;
    void* m_gpuQuery = nullptr;
    void* m_gpuCounter = nullptr;
};

} // namespace slime
