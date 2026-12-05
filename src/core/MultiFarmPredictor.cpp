// v3.15.2（sim-upper）：「模拟上界」V1 模型实现（纯计算；口径见头文件与
// docs/research/3.15.2/sim_upper_model.md）。刻意保持无 Qt / 无全局状态 / 无随机性。

#include "core/MultiFarmPredictor.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace slime {

double multiFarmNormalQuantile(double p)
{
    if (std::isnan(p)) return std::numeric_limits<double>::quiet_NaN();
    if (p <= 0.0) return -std::numeric_limits<double>::infinity();
    if (p >= 1.0) return std::numeric_limits<double>::infinity();

    // Peter J. Acklam 的 inverse normal CDF 近似（公开算法）。
    static const double a[] = { -3.969683028665376e+01, 2.209460984245205e+02,
                                -2.759285104469687e+02, 1.383577518672690e+02,
                                -3.066479806614716e+01, 2.506628277459239e+00 };
    static const double b[] = { -5.447609879822406e+01, 1.615858368580409e+02,
                                -1.556989798598866e+02, 6.680131188771972e+01,
                                -1.328068155288572e+01 };
    static const double c[] = { -7.784894002430293e-03, -3.223964580411365e-01,
                                -2.400758277161838e+00, -2.549732539343734e+00,
                                4.374664141464968e+00,  2.938163982698783e+00 };
    static const double d[] = { 7.784695709041462e-03, 3.224671290700398e-01,
                                2.445134137142996e+00, 3.754408661907416e+00 };
    constexpr double kPLow = 0.02425;
    constexpr double kPHigh = 1.0 - kPLow;

    if (p < kPLow) {
        const double q = std::sqrt(-2.0 * std::log(p));
        return (((((c[0] * q + c[1]) * q + c[2]) * q + c[3]) * q + c[4]) * q + c[5]) /
               ((((d[0] * q + d[1]) * q + d[2]) * q + d[3]) * q + 1.0);
    }
    if (p > kPHigh) {
        const double q = std::sqrt(-2.0 * std::log(1.0 - p));
        return -(((((c[0] * q + c[1]) * q + c[2]) * q + c[3]) * q + c[4]) * q + c[5]) /
               ((((d[0] * q + d[1]) * q + d[2]) * q + d[3]) * q + 1.0);
    }
    const double q = p - 0.5;
    const double r = q * q;
    return (((((a[0] * r + a[1]) * r + a[2]) * r + a[3]) * r + a[4]) * r + a[5]) * q /
           (((((b[0] * r + b[1]) * r + b[2]) * r + b[3]) * r + b[4]) * r + 1.0);
}

int64_t multiFarmCandidateCount(int searchHalf, int scatterHalf)
{
    const int64_t freeHalf = static_cast<int64_t>(searchHalf) - static_cast<int64_t>(scatterHalf);
    if (freeHalf < 0) return 0;
    // 搜索位置在 8 格点阵上：偏移 -8n..8n 共 2n+1 个/轴，去掉越界后
    // 恰为 1 + 4n(n+1) 个（n=0 时仅中心 1 个）。
    const int64_t n = freeHalf / 8;
    const long double count =
        1.0L + 4.0L * static_cast<long double>(n) * static_cast<long double>(n + 1);
    if (count >= static_cast<long double>(std::numeric_limits<int64_t>::max()))
        return std::numeric_limits<int64_t>::max();
    return static_cast<int64_t>(count);
}

MultiFarmSimulatedUpper simulateMultiFarmUpperBound(double probability, int64_t candidateCount,
                                                    int64_t sampleCount, double mean,
                                                    double stddev, double currentBest)
{
    MultiFarmSimulatedUpper out;
    out.existenceProbability = probability;
    out.candidateCount = candidateCount;
    out.sampleCount = sampleCount;
    out.mean = mean;
    out.stddev = stddev;
    out.currentBest = currentBest;
    out.modelTag = "multi-farm-sim-upper-v1";
    out.calibrated = false;

    if (!(probability > 0.0 && probability < 1.0)) return out;
    if (candidateCount <= 0) return out;
    if (sampleCount < 2) return out;
    if (!(stddev > 0.0)) return out;
    if (!std::isfinite(mean) || !std::isfinite(stddev) || !std::isfinite(currentBest)) return out;
    if (mean < 0.0 || currentBest < 0.0) return out;

    // 逐候选「达到或超过 U」概率 = q/N；Φ⁻¹(1-p) = -Φ⁻¹(p)，用尾概率直接算以保
    // 大 N + 小 q 时的数值稳定性（1-q/N 会舍入到 1，p 尾概率不会）。
    const double tail = probability / static_cast<double>(candidateCount);
    const double p = (std::min)((std::max)(tail, 1e-300), 1.0 - 1e-16);
    const double z = -multiFarmNormalQuantile(p);
    const double upper = mean + stddev * z;
    if (!std::isfinite(upper) || upper <= 0.0) return out;

    out.upperScore = upper;
    out.ratio = currentBest / upper;
    out.ok = true;
    return out;
}

} // namespace slime
