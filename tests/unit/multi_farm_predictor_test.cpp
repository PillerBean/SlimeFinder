// v3.15.2（sim-upper）：「模拟上界」V1 纯计算模型单元测试。
// 覆盖：候选位置数公式/64 位饱和、正态分位数端点与已知值、U(q) 单调性、
// 非法输入、ratio（含 >1 不钳制）、模型标签与未标定声明。
#include "core/MultiFarmPredictor.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

static int g_fail = 0;
static void check(bool ok, const char* what)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_fail;
    }
}

static bool near(double a, double b, double tol = 1e-9)
{
    return std::fabs(a - b) <= tol;
}

int main()
{
    using namespace slime;

    // 1) 正态分位数：端点与已知值（Acklam 近似）。
    check(near(multiFarmNormalQuantile(0.5), 0.0, 1e-12), "normal quantile p=0.5 -> 0");
    check(near(multiFarmNormalQuantile(0.975), 1.959963984540054, 1e-6),
          "normal quantile p=0.975 -> 1.959964");
    check(near(multiFarmNormalQuantile(0.001), -3.090232306167813, 1e-6),
          "normal quantile p=0.001 -> -3.090232");
    check(near(multiFarmNormalQuantile(0.8413447460685429), 1.0, 1e-6),
          "normal quantile p=Phi(1) -> 1");
    check(std::isinf(multiFarmNormalQuantile(0.0)) && multiFarmNormalQuantile(0.0) < 0.0,
          "normal quantile p=0 -> -inf");
    check(std::isinf(multiFarmNormalQuantile(1.0)) && multiFarmNormalQuantile(1.0) > 0.0,
          "normal quantile p=1 -> +inf");
    check(std::isnan(multiFarmNormalQuantile(std::numeric_limits<double>::quiet_NaN())),
          "normal quantile NaN -> NaN");
    // 关于 0.5 对称：Φ⁻¹(1-p) = -Φ⁻¹(p)。
    check(near(multiFarmNormalQuantile(0.99), -multiFarmNormalQuantile(0.01), 1e-7),
          "normal quantile symmetry around 0.5");

    // 2) 候选位置数：1 + 4n(n+1)，n = floor((searchHalf-scatterHalf)/8)。
    check(multiFarmCandidateCount(256, 64) == 2401, "candidate count H256/s64 = 2401");
    check(multiFarmCandidateCount(64, 64) == 1, "candidate count zero free half = 1");
    check(multiFarmCandidateCount(0, 0) == 1, "candidate count zero range = 1");
    check(multiFarmCandidateCount(64, 128) == 0, "candidate count negative free half = 0");
    check(multiFarmCandidateCount(250, 64) == 2209, "candidate count non multiple of 8 = 2209");
    // 全图 30M 方块半边、512 方块收集半边：研究文档的 5.625e13 原始位置量级。
    const int64_t fullMap = multiFarmCandidateCount(30000000, 512);
    {
        const long double n = (30000000.0L - 512.0L) / 8.0L;
        const long double expected = 1.0L + 4.0L * n * (n + 1.0L);
        check(fullMap > 0 && std::llabs(fullMap - static_cast<int64_t>(expected)) <= 1,
              "candidate count full map matches 1+4n(n+1)");
        check(fullMap > 50000000000000LL && fullMap < 60000000000000LL,
              "candidate count full map ~5.6e13 raw positions");
    }
    // 极端 int 输入（2147483647 方块）：不得溢出/变负，且仍与 long double 公式一致。
    const int64_t huge = multiFarmCandidateCount(std::numeric_limits<int>::max(), 0);
    {
        const long double n =
            static_cast<long double>(std::numeric_limits<int>::max() / 8);
        const long double expected = 1.0L + 4.0L * n * (n + 1.0L);
        check(huge > 0, "candidate count extreme int positive");
        check(std::llabs(huge - static_cast<int64_t>(expected)) <= 1,
              "candidate count extreme int no overflow");
        check(static_cast<long double>(huge) <
                  static_cast<long double>(std::numeric_limits<int64_t>::max()),
              "candidate count extreme int below INT64_MAX");
    }

    // 3) 非法输入 -> ok=false。
    const auto base = simulateMultiFarmUpperBound(0.05, 10000, 1000, 1000.0, 100.0, 900.0);
    check(base.ok, "simulate baseline ok");
    check(base.calibrated == false && base.modelTag && base.modelTag[0] != '\0',
          "simulate exposes uncalibrated model tag");
    check(near(base.existenceProbability, 0.05), "simulate echoes probability");
    check(base.candidateCount == 10000 && base.sampleCount == 1000, "simulate echoes inputs");
    {
        const auto badQ = simulateMultiFarmUpperBound(0.0, 10000, 1000, 1000.0, 100.0, 900.0);
        check(!badQ.ok, "q=0 invalid");
        const auto badQ2 = simulateMultiFarmUpperBound(1.0, 10000, 1000, 1000.0, 100.0, 900.0);
        check(!badQ2.ok, "q=1 invalid");
        const auto badQ3 = simulateMultiFarmUpperBound(-0.1, 10000, 1000, 1000.0, 100.0, 900.0);
        check(!badQ3.ok, "negative q invalid");
        const auto badQ4 = simulateMultiFarmUpperBound(1.5, 10000, 1000, 1000.0, 100.0, 900.0);
        check(!badQ4.ok, "q>1 invalid");
        const auto nanQ =
            simulateMultiFarmUpperBound(std::numeric_limits<double>::quiet_NaN(), 10000, 1000,
                                        1000.0, 100.0, 900.0);
        check(!nanQ.ok, "NaN q invalid");
        const auto noCand = simulateMultiFarmUpperBound(0.05, 0, 1000, 1000.0, 100.0, 900.0);
        check(!noCand.ok, "candidateCount=0 invalid");
        const auto fewSamples =
            simulateMultiFarmUpperBound(0.05, 10000, 1, 1000.0, 100.0, 900.0);
        check(!fewSamples.ok, "sampleCount<2 invalid");
        const auto zeroStd = simulateMultiFarmUpperBound(0.05, 10000, 1000, 1000.0, 0.0, 900.0);
        check(!zeroStd.ok, "stddev=0 invalid");
        const auto negStd = simulateMultiFarmUpperBound(0.05, 10000, 1000, 1000.0, -100.0, 900.0);
        check(!negStd.ok, "negative stddev invalid");
        const auto infMean = simulateMultiFarmUpperBound(
            0.05, 10000, 1000, std::numeric_limits<double>::infinity(), 100.0, 900.0);
        check(!infMean.ok, "non-finite mean invalid");
        const auto negBest = simulateMultiFarmUpperBound(0.05, 10000, 1000, 1000.0, 100.0, -1.0);
        check(!negBest.ok, "negative currentBest invalid");
    }

    // 4) U(q) 单调：q 越小，上界越高（同一分布/候选数）。
    {
        const double u25 = simulateMultiFarmUpperBound(0.25, 10000, 1000, 1000.0, 100.0, 900.0)
                               .upperScore;
        const double u05 = simulateMultiFarmUpperBound(0.05, 10000, 1000, 1000.0, 100.0, 900.0)
                               .upperScore;
        const double u01 = simulateMultiFarmUpperBound(0.001, 10000, 1000, 1000.0, 100.0, 900.0)
                               .upperScore;
        check(u25 < u05 && u05 < u01, "upper bound monotonic in q (lower q -> higher U)");
        check(u05 > 1000.0, "upper bound above mean");
        // 研究文档的 R=1e4、5% 参考量级：z≈4.417，U≈mean+4.417σ。
        check(near(u05, 1000.0 + 100.0 * 4.417174, 0.5),
              "U(q=5%, N=1e4) matches z~4.417 reference");
    }
    // 候选数越大 U 越高（同一 q/分布）。
    {
        const double smallN =
            simulateMultiFarmUpperBound(0.05, 1000, 1000, 1000.0, 100.0, 900.0).upperScore;
        const double bigN =
            simulateMultiFarmUpperBound(0.05, 100000000, 1000, 1000.0, 100.0, 900.0).upperScore;
        check(bigN > smallN, "upper bound grows with candidate count");
    }

    // 5) ratio 精确值 + >100% 不钳制。
    {
        // candidateCount=1 时 tail=q；构造 q=1-Φ(1) 使 z 恰为 1。
        const double q = 1.0 - 0.8413447460685429;
        const auto r = simulateMultiFarmUpperBound(q, 1, 100, 1000.0, 100.0, 900.0);
        check(r.ok, "ratio candidateCount=1 ok");
        check(near(r.upperScore, 1100.0, 1e-6), "ratio U = mean + stddev (z=1)");
        check(near(r.ratio, 900.0 / 1100.0, 1e-9), "ratio = currentBest / U");
        const auto over = simulateMultiFarmUpperBound(0.05, 100, 100, 1000.0, 100.0, 5000.0);
        check(over.ok && over.ratio > 1.0, "ratio allowed above 100% (not clamped)");
        const auto zeroBest = simulateMultiFarmUpperBound(0.05, 100, 100, 1000.0, 100.0, 0.0);
        check(zeroBest.ok && near(zeroBest.ratio, 0.0), "ratio 0 when currentBest=0");
    }

    // 6) 大候选数 + 小 q 的数值稳定性：尾概率不能被 1-tail 舍入吞掉。
    {
        const auto r = simulateMultiFarmUpperBound(0.001, 56250000000000LL, 64, 1000.0, 100.0,
                                                   900.0);
        check(r.ok && std::isfinite(r.upperScore), "huge candidate count finite U");
        check(r.upperScore > 1000.0 + 100.0 * 6.0, "huge candidate count z tail is large");
        const auto r2 = simulateMultiFarmUpperBound(0.25, 56250000000000LL, 64, 1000.0, 100.0,
                                                    900.0);
        check(r2.ok && r2.upperScore < r.upperScore, "huge candidate count U monotonic in q");
    }

    if (g_fail == 0) {
        std::printf("multi_farm_predictor_tests: OK\n");
        return 0;
    }
    std::printf("multi_farm_predictor_tests: %d failure(s)\n", g_fail);
    return 1;
}
