// v3.15.3：多人农场 GPU 预处理上限（纯函数，可单测；Qt/OpenCL 无关）。
//
// 背景（用户反馈：GPU 已启用但多人农场精确档没用上 GPU）：
// - MultiFarmPlanner 原实现把 GPU 位图预取硬编码为「区块格 ≤ 16M」、把 GPU 窗口评分
//   硬编码为「候选 ≤ 8M」；而精确档本身允许到 32M 区块格。于是 16M~32M 的中大范围
//   会被静默踢回 CPU，用户在结果里看不到任何 GPU 说明。
// - 这些上限的真实约束是 GPU 显存：位图 word 约 1 bit/格、权重 8 B/格、窗口得分输出
//   8 B/候选。按设备显存留出余量后，绝大多数现代显卡都能覆盖精确档允许的全部范围。
// - 显存未知（提供者未实现 globalMemBytes()，如测试 mock）时沿用旧保守上限，
//   保证既有测试/行为可预测；真实 GpuScan 实现均会填 CL_DEVICE_GLOBAL_MEM_SIZE。
#pragma once

#include <cstdint>

namespace slime {

namespace multifarm_gpu_limits {

// GPU 位图预取 + 权重表同时驻留的估算字节数/区块格：
//   位图 word 1 bit ≈ 0.125 B/格，权重 int64 = 8 B/格，向上取整到 9 B/格。
constexpr uint64_t kStageBytesPerCell = 9;

// 只允许 GPU 预处理占用设备显存的 1/8，给驱动/其它缓冲留余量。
constexpr uint64_t kVramDivisor = 8;

// 与精确档 CPU 内存上限一致：超过该范围精确档本身就会拒绝（见 planMultiFarm）。
constexpr int64_t kExactTierMaxCells = 32LL * 1024 * 1024;

// 未知显存时的保守回退（保持旧行为：位图 16M 格、候选 8M）。
constexpr int64_t kUnknownVramBitmapCells = 16LL * 1024 * 1024;
constexpr int64_t kUnknownVramScoreCandidates = 8LL * 1024 * 1024;

// 窗口得分输出上限（32M 候选 × 8 B = 256 MB 主机/设备缓冲）。
constexpr int64_t kScoreCandidateHardCap = 32LL * 1024 * 1024;

} // namespace multifarm_gpu_limits

// GPU 位图（slime words + chunk weights）可预取的区块格上限。
inline int64_t multiFarmGpuBitmapCellLimit(uint64_t vramBytes)
{
    using namespace multifarm_gpu_limits;
    if (vramBytes == 0) return kUnknownVramBitmapCells;
    const uint64_t byVram = (vramBytes / kVramDivisor) / kStageBytesPerCell;
    if (byVram >= static_cast<uint64_t>(kExactTierMaxCells)) return kExactTierMaxCells;
    return static_cast<int64_t>(byVram);
}

// GPU 窗口得分可批量计算的候选数上限（需先在显存驻留位图+权重，再开输出缓冲）。
inline int64_t multiFarmGpuScoreCandidateLimit(uint64_t vramBytes, int64_t chunkCells)
{
    using namespace multifarm_gpu_limits;
    if (vramBytes == 0) return kUnknownVramScoreCandidates;
    const uint64_t budget = vramBytes / kVramDivisor;
    const uint64_t stage =
        chunkCells > 0 ? static_cast<uint64_t>(chunkCells) * kStageBytesPerCell : 0;
    if (stage >= budget) return 0;
    const uint64_t byVram = (budget - stage) / sizeof(int64_t);
    if (byVram >= static_cast<uint64_t>(kScoreCandidateHardCap)) return kScoreCandidateHardCap;
    return static_cast<int64_t>(byVram);
}

} // namespace slime
