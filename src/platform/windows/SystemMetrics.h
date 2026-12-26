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

// Windows 系统/进程资源采样器（v3.19.1 对齐任务管理器口径）：
//   CPU = **本进程**占整机 CPU 容量百分比（GetProcessTimes / GetSystemTimes，与任务管理器进程列同口径）；
//   GPU = **本进程**的 GPU Engine Utilization 之和（按 pid_<当前进程>_ 过滤，不再混入 AMD Software 等其它进程）；
//   RAM = 系统物理内存占用率。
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
    std::uint64_t m_prevProcKernel = 0;
    std::uint64_t m_prevProcUser = 0;
    bool m_cpuValid = false;
    bool m_procCpuValid = false;
    bool m_gpuValid = false;
    bool m_gpuFirstCollect = true;
    void* m_gpuQuery = nullptr;
    void* m_gpuCounter = nullptr;
};

} // namespace slime
