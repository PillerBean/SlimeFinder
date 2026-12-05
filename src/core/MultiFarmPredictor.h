#pragma once

// v3.15.2（sim-upper）：多人农场「模拟上界」V1（经验模拟，未标定）纯计算模块。
//
// 语义（与 docs/research/3.15.2/time_quality_model.md 的 5% 存在上界一致，但口径不同）：
//   用户给定存在概率 q：搜完整个区域时，只有 q 概率实际存在达到该模拟上界的优质结果。
//   本模型不假设 10% 独立网格、不假设窗口不重叠，也不硬编码任何理论 U；
//   它使用本次搜索「逐评估位置最优分」的经验均值/标准差，按正态极值近似估计
//   全区域候选数 N_pos 下的 q 分位：
//
//     N_pos = 1 + 4·n·(n+1)，n = floor((searchHalf - scatterHalf) / 8)
//     U     = mean + stddev · Φ⁻¹(1 - q / N_pos)
//     ratio = currentBest / U
//
// 重要口径与免责：
//   * 这是统计模拟参考，不是严格数学上界，也不是已标定的真实概率；
//   * 采样位置在空间上相关、快速档还是自适应采样，因此等价独立候选数远小于 N_pos；
//     V1 未做 R_eff / 跨世界校准，结果只能作为「本次运行的模拟参考线」；
//   * ratio 允许 > 1：若模型口径与观测不一致（U ≤ 当前最优），模块原样返回 >100%，
//     UI 会显示「模拟口径超出，需标定」，绝不静默钳制；
//   * 本模块只做纯浮点计算，不依赖 Qt、不读写文件、无随机性，便于单元测试。

#include <cstdint>

namespace slime {

struct MultiFarmSimulatedUpper {
    bool ok = false;
    double existenceProbability = 0.0;   // q（0..1）
    int64_t candidateCount = 0;          // 全区域原始位置数（非有效独立候选数）
    int64_t sampleCount = 0;             // 参与统计的已评估位置数
    double mean = 0.0;                   // 逐位置最优分均值（与 currentBest 同单位）
    double stddev = 0.0;                 // 样本标准差（n-1 口径）
    double upperScore = 0.0;             // 模拟上界 U
    double currentBest = 0.0;            // 当前最优分
    double ratio = 0.0;                  // currentBest / U；可 > 1（不钳制）
    const char* modelTag = "multi-farm-sim-upper-v1";  // 模型标签（展示/日志用）
    bool calibrated = false;             // V1 明确未标定
};

// 标准正态分位数 Φ⁻¹(p)（Acklam 近似，相对误差 ~1e-9）。
// 端点约定：p <= 0 → -inf；p >= 1 → +inf；NaN → NaN。
double multiFarmNormalQuantile(double p);

// 全区域「原始位置数」：小方形中心在 8 格点阵上从中心向外可取的格子数。
// freeHalf = searchHalf - scatterHalf（与 MultiFarmOptions 同单位）；freeHalf < 0 → 0。
// 结果用 64 位饱和计算，极端输入不会溢出（最大约 2.9e17 << INT64_MAX）。
int64_t multiFarmCandidateCount(int searchHalf, int scatterHalf);

// 模拟上界 V1。probability 为 q（0..1，开区间）；sampleCount/mean/stddev 为逐评估位置
// 得分统计（由 MultiFarmScoreStats 提供，单位任意，只要与 currentBest 一致）。
// 以下情况 ok=false：q 非法、候选数 <=0、样本数 <2、stddev <=0、输入非有限、
// U 非有限或 <=0。ratio 在 U>0 时总会被计算（即使 >1）。
MultiFarmSimulatedUpper simulateMultiFarmUpperBound(double probability, int64_t candidateCount,
                                                    int64_t sampleCount, double mean,
                                                    double stddev, double currentBest);

} // namespace slime
