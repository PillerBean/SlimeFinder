#pragma once

// v3.15.x（perf-multi-farm）：多人农场「快速全图」搜索档（实现细节头，不对外公开）。
//
// 快速全图档使用粗→细自适应采样，内存与搜索范围无关，可在超大/全图范围完成；
// 质量明确不保证（只保证返回合法方案，取消/超时不会为空）。
//
// v3.15.5（fast-gpu）：真实 GPU 加速（GPU 启用且显存/候选容量允许时实际使用；v3.16.x 不再因预估耗时/预算自动切 CPU）：
// - 全局栅格模式（中等范围）：GPU 一次算出整张 8 格点阵 256×256 加权窗口得分表，
//   搜索期候选单窗口得分改为查表（与 CPU 前缀和逐位一致）；
// - 局部栅格模式（全图/超大范围）：GPU 把同批互相重叠的采样位置合并成稠密瓦片位图，
//   群系权重回调按瓦片去重后复用（与 CPU 逐位置构建逐位一致）；
// - 结果诊断字段 gpuUsed/gpuScoreUsed/... 如实反映实际使用情况；详见
//   docs/research/3.15.5/fast_gpu.md。
//
// v3.15.2（fast-quality）：改为「预算驱动」的自适应细化：
// - 时间预算不仅用于「到期停止」，还用于决定每轮粗采样密度、细化区域/深度、
//   候选点阵抽样密度；预算越大，粗采样越密、细化层数越多、单点候选越完整；
// - 中等范围在预算足够时逐步加密到 8 格点阵全枚举（此时与精确档逐点等价）；
// - 超大范围按预算铺开更多粗采样代数（逐级步长减半），不会在固定小样本后立即停止；
// - 预算规模（含全图数小时级）不影响内存上界：位置按批生成、局部栅格按批构造；
// - 取消/预算检查在批次边界与栅格构建期间进行，超大预算只改变工作量，不改变响应性。

#include "core/MultiFarmPlanner.h"

namespace slime {

// 快速全图档全图耗时估计（3 参数版 = 「质量档」：以数小时参考预算估计收敛工作量；
// 单线程等价口径，未考虑多线程并行收益，因此实际墙钟时间通常更短）。
MultiFarmEstimate estimateMultiFarmFastTime(int searchHalf, int scatterHalf, int portalCount);

// v3.15.2：预算感知的快速全图档估计。
//   timeBudgetMs > 0：按该预算规划，返回「预算内实际执行」的预测：
//     - seconds ≈ 该预算的实际墙钟（未收敛时主搜索 + 尾段会跑满预算；能提前收敛时返回收敛耗时）；
//     - smallSquareCount = 预算内预计实际处理的位置数（含末代未完成部分与尾段铺开）；
//   timeBudgetMs = 0：等价于 3 参数版（数小时参考质量档，语义为「计划工作量」而非实际墙钟）。
MultiFarmEstimate estimateMultiFarmFastTime(int searchHalf, int scatterHalf, int portalCount,
                                            int64_t timeBudgetMs);

// 快速全图档规划入口（由 planMultiFarm 按 MultiFarmSearchMode 分派）。
// 语义（v3.15.2）：
// - timeBudgetMs = 0（不限时）：持续逐级加密，直到 8 格点阵全枚举（中等范围会「收敛」完成）
//   或用户取消；超大范围全枚举不可达时持续工作到取消。
// - timeBudgetMs > 0：预算耗尽即返回当前已知最优（complete=false, cancelled=false），
//   预算内完成全部计划加密即 complete=true。
MultiFarmResult planMultiFarmFast(const MultiFarmOptions& opts);

// v3.15.2（fast-hours 审计修复）测试/诊断专用：快速档统一的首代粗采样步长。
// 返回 8·2^k（预算不参与选择；所有预算从同一最粗代开始逐代严格减半，保证采样序列
// 在任意两个预算之间前缀嵌套）；配置非法时返回 0。
int fastTierFirstStep(int searchHalf, int scatterHalf, int portalCount, int64_t timeBudgetMs);

// v3.15.5（fast-gpu）测试/诊断专用：GPU 路径与 CPU 路径的逐位一致性探针（不跑完整搜索）。
//
// 快速档的 GPU 加速分两条路径（见 docs/research/3.15.5/fast_gpu.md）：
// 1) 全局栅格模式（中等范围）：GPU 一次算完整张 8 格点阵的 256×256 加权窗口得分表，
//    搜索期单窗口得分变成查表；等价性由「整表逐项 == CPU 逐窗口整数求和」保证。
// 2) 局部栅格模式（全图/超大范围）：GPU 把同批互相重叠的采样位置合并成局部瓦片位图，
//    权重回调按瓦片去重；等价性由「瓦片构建的栅格位图/权重前缀和 == CPU 回调逐位置构建」保证。
//
// fastGpuScoreTableParity：按 opts 的搜索范围构建全局栅格 + GPU 窗口得分表，再逐项用
// CPU 直接逐区块整数求和重算同一窗口得分，返回是否全部逐位一致（不依赖搜索线程数）。
// 需要 opts.gpu 非空且全局栅格模式可行；前置条件不满足时返回 false 并在 err 说明。
bool fastGpuScoreTableParity(const MultiFarmOptions& opts, std::string* err);

// fastGpuTileRasterParity：在中心附近生成 batchPositions 个 8 格点阵上互相重叠的小方形，
// 分别用 GPU 局部瓦片路径与 CPU 回调路径构建每个位置的栅格，逐位比较史莱姆位图和权重
// 前缀和。需要 opts.gpu 非空且瓦片路径可行；否则返回 false 并在 err 说明。
bool fastGpuTileRasterParity(const MultiFarmOptions& opts, int batchPositions, std::string* err);

// v3.19.0（strict-backend）：严格 GPU 快速档（MultiFarmOptions::gpuRequired=true）说明：
// - 只走 GPU 路径：全局栅格模式用 GPU 位图 + GPU 群系权重网格 + 分块 GPU window_scores 得分表；
//   局部（全图/超大范围）模式用 GPU 稠密瓦片/单点 GPU 瓦片位图 + 逐瓦片 GPU 群系权重网格 +
//   逐位置分块 GPU window_scores 得分表；
// - 任一必需 GPU 阶段失败/缺失（GPU 未提供、不可用、位图失败、得分失败、显存连最小分块
//   都放不下等）→ 整个计划失败，error / gpu*SkipReason 写明原因，绝不改走 CPU 位图或
//   CPU 窗口得分；范围/预算/瓦片收益门槛/VRAM/整表容量上限不再触发 CPU 后端；
// - v3.19.x（strict-biome）：群系权重（含 large/single）不再调用 CPU chunkWeight；严格成功时
//   result.gpuWeightUsed==true、gpuWeightCells>0、gpuWeightSkipReason 为空。
// - v3.19.x（strict-fast-eval）：严格全局栅格模式下，逐位置「候选抽样/排序 + 2 轮局域
//   交换 + 并集评分」整体由 GPU 内核 `fast_eval_positions` 完成（内核/契约见
//   docs/planning/strict_fast_eval_gpu_notes.md）；K<=8、poolN<=32；采样/细化/归并/
//   工具人后处理与 CPU 快速档完全一致。v3.19.x（strict-fast-local-wire）：局部（全图）模式
//   也已接入同一内核的 per-position 前缀模式（RasterStorage.weight → 子格前缀 + meta）。
//   K>8 等超限批次仍沿用旧 CPU evaluateFastPosition 并在诊断中写明。
//
// fastGpuStrictScoreTableParity：严格模式分块 GPU 窗口得分表 vs CPU 逐窗口求和的逐项一致性
// 探针。chunkCandidates 为每次 GPU 调用候选块上限（0 = 严格模式默认 1M），可传较小值强制
// 验证 nz 带/x 切分、子区域重打包与拼接；需要 opts.gpu 可用且全局栅格内存可行。
bool fastGpuStrictScoreTableParity(const MultiFarmOptions& opts, int64_t chunkCandidates,
                                   std::string* err);

// fastGpuStrictLocalParity：严格局部路径（全图/超大范围模式）一致性探针。对中心附近
// positions（1..64）个 8 格点阵位置依次验证：
//  1) 单点 GPU 瓦片栅格 == CPU 回调栅格（slime / 权重前缀和逐位一致）；
//  2) 分块 GPU 窗口得分表 == CPU 前缀和 singleWindowScore（整个候选矩形逐项一致）；
//  3) evaluateFastPosition 的 CPU 评分与 GPU 表评分结果（得分/候选/局部搜索结果）逐位一致。
// 若这些位置可聚成稠密簇，还会用簇的 union GPU 瓦片（superset source）重算并逐项验证
// 得分表切片路径（严格模式局部路径对密集成簇位置实际使用的分支）同样与 CPU 一致。
// chunkCandidates 语义同 fastGpuStrictScoreTableParity（可传小值强制分块）。
bool fastGpuStrictLocalParity(const MultiFarmOptions& opts, int positions, int64_t chunkCandidates,
                              std::string* err);

} // namespace slime
