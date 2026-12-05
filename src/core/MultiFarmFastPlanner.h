#pragma once

// v3.15.x（perf-multi-farm）：多人农场「快速全图」搜索档（实现细节头，不对外公开）。
//
// 快速全图档使用粗→细自适应采样，内存与搜索范围无关，可在超大/全图范围完成；
// 质量明确不保证（只保证返回合法方案，取消/超时不会为空）。

#include "core/MultiFarmPlanner.h"

namespace slime {

// 快速全图档全图耗时估计（单线程参考值；样本数模型见实现文件）。
MultiFarmEstimate estimateMultiFarmFastTime(int searchHalf, int scatterHalf, int portalCount);

// 快速全图档规划入口（由 planMultiFarm 按 MultiFarmSearchMode 分派）。
MultiFarmResult planMultiFarmFast(const MultiFarmOptions& opts);

} // namespace slime
