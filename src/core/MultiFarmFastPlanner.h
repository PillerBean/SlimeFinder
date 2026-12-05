#pragma once

// v3.15.x（perf-multi-farm）：多人农场「快速全图」搜索档（实现细节头，不对外公开）。
//
// 快速全图档使用粗→细自适应采样，内存与搜索范围无关，可在超大/全图范围完成；
// 质量明确不保证（只保证返回合法方案，取消/超时不会为空）。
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
//   timeBudgetMs > 0：按该预算规划的工作量估计（墙钟秒数，按参考线程数估算）；
//   timeBudgetMs = 0：等价于 3 参数版（数小时参考质量档）。
// 返回的 smallSquareCount 为计划采样位置数（粗采样 + 细化 + 候选加密重评估）。
MultiFarmEstimate estimateMultiFarmFastTime(int searchHalf, int scatterHalf, int portalCount,
                                            int64_t timeBudgetMs);

// 快速全图档规划入口（由 planMultiFarm 按 MultiFarmSearchMode 分派）。
// 语义（v3.15.2）：
// - timeBudgetMs = 0（不限时）：持续逐级加密，直到 8 格点阵全枚举（中等范围会「收敛」完成）
//   或用户取消；超大范围全枚举不可达时持续工作到取消。
// - timeBudgetMs > 0：预算耗尽即返回当前已知最优（complete=false, cancelled=false），
//   预算内完成全部计划加密即 complete=true。
MultiFarmResult planMultiFarmFast(const MultiFarmOptions& opts);

} // namespace slime
