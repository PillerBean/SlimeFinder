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

// ---------------------------------------------------------------- v3.15.5（fast-gpu）
//
// 快速全图档的 GPU 路径上限（与精确档共用 staging 公式，但额外受主机内存/预算约束）：
//
// 背景（可行性 spike，docs/research/3.15.5/fast_gpu.md）：
// - 快速档「全局栅格模式」（中等范围，全局栅格可行）里，单窗口候选评分的 CPU 前缀和
//   是纯并行计算；GPU 用 window_scores 内核一次算出整张 8 格点阵窗口得分表后，
//   该阶段变成 O(1) 查表 —— 实测 8192 方块范围 420 万候选仅 ~26 ms（167M 候选/秒）。
//   表本身 8 B/候选，必须限制主机内存；v3.16.x 起不再用「预估耗时 ≤ 预算」门控，
//   只要显存/候选容量允许就优先 GPU（即使更慢），容量不足才回退。
// - 快速档「局部栅格模式」（全图/超大范围）：GPU 只能替换串行回调里的史莱姆位图部分；
//   单位置稠密栅格（约 32×32 区块）一次 GPU 扫描固定开销 ~130~180 µs，而 CPU 位图
//   回调只要几 µs —— 逐位置预取没有收益。真正可行的是「稠密批次局部瓦片」：把同批
//   互相重叠的采样位置合并成一个 GPU 位图瓦片，权重回调按瓦片去重（从每位置 ~106 次
//   降到瓦片 ~几百次），靠共享权重回本。瓦片过大/不重叠时自动回退 CPU。
constexpr int64_t kFastGpuScoreTableMaxCandidates = 8LL * 1024 * 1024; // 64 MB 主机表
// 保守建表时间模型：20M 候选/秒（实测 117M~168M/s，取 6~8x 余量）+ 回读 5 GB/s。
constexpr int64_t kFastGpuScoreBuildCandPerSecond = 20LL * 1000 * 1000;
constexpr int64_t kFastGpuReadbackBytesPerSecond = 5LL * 1000 * 1000 * 1000;

// 单个 GPU 局部瓦片的区块格上限（约 17 B/格峰值：位图 1B + 权重 8B + 前缀在位置侧）。
constexpr int64_t kFastGpuTileMaxCells = 2LL * 1024 * 1024;

// ---------------------------------------------------------------- v3.19.0（strict-backend）
//
// 严格 GPU 快速档的窗口得分分块上限：每次 GPU window_scores 调用的候选数上限（输出 8 MB）。
// 严格模式下不再用「整表 64 MB / 显存候选上限」决定是否改走 CPU；改为把候选矩形按
// nz 带（必要时再按 x）切块，每块只上传覆盖该块候选窗口的最小栅格切片并调用同一内核，
// 结果拼回完整表。分块只是 GPU 工作量的切分，不改变任何得分（与 CPU 逐窗口求和逐位一致）。
constexpr int64_t kStrictGpuScoreChunkCandidates = 1LL << 20;

} // namespace multifarm_gpu_limits

// 瓦片共享收益门槛：并集 bbox 至少比「逐位置栅格面积之和」小 25% 才值得走 GPU 瓦片
// （否则权重回调反而比逐个位置更多）。等价的整数比较：bbox*4 <= sum*3。
inline bool fastGpuTileWorthwhile(int64_t bboxCells, int64_t sumCells)
{
    return bboxCells > 0 && sumCells > 0 && bboxCells * 4 <= sumCells * 3;
}

// 保守建表耗时估计（微秒），仅用于诊断/说明；v3.16.x 起不再作为自动切 CPU 的门控。
inline int64_t fastGpuScoreTableEstUs(int64_t candidates)
{
    using namespace multifarm_gpu_limits;
    if (candidates <= 0) return 0;
    const int64_t computeUs =
        (candidates * 1000 * 1000 + kFastGpuScoreBuildCandPerSecond - 1) / kFastGpuScoreBuildCandPerSecond;
    const int64_t readbackUs =
        (candidates * static_cast<int64_t>(sizeof(int64_t)) * 1000 * 1000 +
         kFastGpuReadbackBytesPerSecond - 1) /
        kFastGpuReadbackBytesPerSecond;
    return computeUs + readbackUs;
}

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

// 快速档 GPU 窗口得分表的候选数上限：取设备显存自适应上限与主机 64MB 表上限的较小者。
inline int64_t fastGpuScoreTableCandidateLimit(uint64_t vramBytes, int64_t gridCells)
{
    using namespace multifarm_gpu_limits;
    const int64_t byVram = multiFarmGpuScoreCandidateLimit(vramBytes, gridCells);
    return (byVram < kFastGpuScoreTableMaxCandidates) ? byVram : kFastGpuScoreTableMaxCandidates;
}

} // namespace slime
