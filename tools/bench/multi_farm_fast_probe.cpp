// v3.15.2：多人农场「快速全图档」研究/回归探针（纯核心，无 Qt/GUI；不随发布包分发）。
//
// 用途：
// - 用与 GUI 完全一致的史莱姆判定（SlimeEngine）与群系权重（BiomeMap + spawnWeight）回调，
//   测量快速档在不同时间预算下的得分/耗时，并与精确档（可行范围内）比较质量差距；
// - 通过环境变量覆盖参数，便于批量实验：
//     SLIME_MF_SEED / SLIME_MF_CENTER_X / SLIME_MF_CENTER_Z / SLIME_MF_SEARCH_HALF /
//     SLIME_MF_SCATTER_HALF / SLIME_MF_K / SLIME_MF_THREADS /
//     SLIME_MF_MODE (fast|exact) / SLIME_MF_BUDGET_MS (逗号分隔的预算列表；0=无限) /
//     SLIME_MF_REPEAT (默认 1)
// - 输出一行一个配置（key=value，便于脚本解析）：
//     [MF] mode=fast half=1024 scatter=128 K=2 budget_ms=2000 elapsed_ms=... complete=...
//          cancelled=0 ok=1 score=... scaled=... portals=2 tools=... samples=...
//
// 说明：本工具只用于研究与验证；正式产品路径仍是 GUI 的 planMultiFarm。

#include "core/BiomeMap.h"
#include "core/MultiFarmFastPlanner.h"
#include "core/MultiFarmPlanner.h"
#include "core/SlimeEngine.h"
#include "core/SpawnWeights.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace {

int envInt(const char* name, int def)
{
    const char* v = std::getenv(name);
    return (v && *v) ? std::atoi(v) : def;
}

int64_t envI64(const char* name, int64_t def)
{
    const char* v = std::getenv(name);
    return (v && *v) ? static_cast<int64_t>(std::atoll(v)) : def;
}

int64_t nowMsSteady()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::vector<int64_t> parseBudgets(const char* text)
{
    std::vector<int64_t> out;
    if (!text || !*text) {
        out.push_back(2000);
        return out;
    }
    std::string s(text);
    size_t pos = 0;
    while (pos <= s.size()) {
        const size_t comma = s.find(',', pos);
        const std::string part = s.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
        if (!part.empty()) out.push_back(std::atoll(part.c_str()));
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
    if (out.empty()) out.push_back(0);
    return out;
}

const char* modeName(slime::MultiFarmSearchMode m)
{
    return m == slime::MultiFarmSearchMode::FastFullMap ? "fast" : "exact";
}

} // namespace

int main()
{
    const int64_t seed = envI64("SLIME_MF_SEED", 0);
    const int centerX = envInt("SLIME_MF_CENTER_X", 0);
    const int centerZ = envInt("SLIME_MF_CENTER_Z", 0);
    const int searchHalf = envInt("SLIME_MF_SEARCH_HALF", 1024);
    const int scatterHalf = envInt("SLIME_MF_SCATTER_HALF", 128);
    const int portalCount = envInt("SLIME_MF_K", 2);
    const int threads = envInt("SLIME_MF_THREADS", 0);
    const char* modeText = std::getenv("SLIME_MF_MODE");
    const bool wantFast = !modeText || !*modeText || std::strcmp(modeText, "fast") == 0;
    const int repeat = (std::max)(1, envInt("SLIME_MF_REPEAT", 1));

    slime::BiomeMap biome;
    const int versionId = slime::defaultJavaVersionId();
    if (!biome.init(versionId, seed)) {
        std::fprintf(stderr, "[MF] biome init failed\n");
        return 2;
    }
    const int lowestY = versionId >= 5 ? -63 : 1;

    std::printf("[MF] config seed=%lld version=%d center=(%d,%d) half=%d scatter=%d K=%d "
                "threads=%d lowestY=%d\n",
                static_cast<long long>(seed), versionId, centerX, centerZ, searchHalf, scatterHalf,
                portalCount, threads, lowestY);
    {
        const slime::MultiFarmEstimate quality =
            slime::estimateMultiFarmFastTime(searchHalf, scatterHalf, portalCount);
        std::printf("[MF] estimate mode=fast-quality ok=%d samples=%lld seconds=%.3f "
                    "low=%.3f high=%.3f\n",
                    quality.ok ? 1 : 0, static_cast<long long>(quality.smallSquareCount),
                    quality.seconds, quality.lowSeconds, quality.highSeconds);
        const char* budgetText = std::getenv("SLIME_MF_BUDGET_MS");
        if (budgetText && *budgetText) {
            // v3.15.2（fast-hours 研究）：逐一输出预算列表里每个预算的估计；
            // SLIME_MF_ESTIMATE_ONLY=1 时只打印估计（不跑搜索），便于成本模型对拍。
            const std::vector<int64_t> estimateBudgets = parseBudgets(budgetText);
            const bool estimateOnly = std::getenv("SLIME_MF_ESTIMATE_ONLY") != nullptr;
            for (int64_t budget : estimateBudgets) {
                if (budget <= 0) continue;
                const slime::MultiFarmEstimate budgetEst =
                    slime::estimateMultiFarmFastTime(searchHalf, scatterHalf, portalCount, budget);
                std::printf("[MF] estimate mode=fast-budget budget_ms=%lld ok=%d samples=%lld "
                            "seconds=%.3f low=%.3f high=%.3f\n",
                            static_cast<long long>(budget), budgetEst.ok ? 1 : 0,
                            static_cast<long long>(budgetEst.smallSquareCount),
                            budgetEst.seconds, budgetEst.lowSeconds, budgetEst.highSeconds);
            }
            if (estimateOnly) {
                std::fflush(stdout);
                return 0;
            }
        }
        std::fflush(stdout);
    }

    // v3.15.2（fast-tier 研究）：回调单次成本标定（与 planner 的成本模型常数对齐）。
    if (std::getenv("SLIME_MF_CALIBRATE")) {
        const int n = 20000;
        int64_t sinkSlime = 0;
        int64_t sinkWeight = 0;
        auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < n; ++i) sinkSlime += slime::SlimeEngine::isSlimeChunkJava(seed, i, i * 3);
        auto t1 = std::chrono::steady_clock::now();
        for (int i = 0; i < n; ++i) {
            const int biomeId = biome.biomeAtY(i * 16 + 8, lowestY, i * 48 + 8, 1);
            sinkWeight += slime::spawnWeight(biomeId, slime::Platform::Java) > 0.0 ? 1 : 0;
        }
        auto t2 = std::chrono::steady_clock::now();
        const double us1 = std::chrono::duration<double, std::micro>(t1 - t0).count() / n;
        const double us2 = std::chrono::duration<double, std::micro>(t2 - t1).count() / n;
        std::printf("[MF] calibrate slime_us=%.3f weight_us=%.3f sink=%lld/%lld\n", us1, us2,
                    static_cast<long long>(sinkSlime), static_cast<long long>(sinkWeight));
        std::fflush(stdout);
    }

    for (int rep = 0; rep < repeat; ++rep) {
        const std::vector<int64_t> budgets = parseBudgets(std::getenv("SLIME_MF_BUDGET_MS"));
        for (int64_t budget : budgets) {
            slime::MultiFarmOptions opt;
            opt.version = slime::Version::Java;
            opt.seed = seed;
            opt.centerX = centerX;
            opt.centerZ = centerZ;
            opt.searchHalf = searchHalf;
            opt.scatterHalf = scatterHalf;
            opt.portalCount = portalCount;
            opt.mode = wantFast ? slime::MultiFarmSearchMode::FastFullMap
                                : slime::MultiFarmSearchMode::Exhaustive;
            opt.threads = threads;
            opt.timeBudgetMs = budget;
            opt.toolY = lowestY;
            opt.gpu = nullptr;
            opt.isSlimeChunk = [seed](int cx, int cz) {
                return slime::SlimeEngine::isSlimeChunkJava(seed, cx, cz);
            };
            opt.chunkWeight = [&biome, lowestY](int cx, int cz) -> double {
                const int bx = cx * 16 + 8;
                const int bz = cz * 16 + 8;
                const int biomeId = biome.biomeAtY(bx, lowestY, bz, 1);
                if (biomeId < 0) return 0.0;
                return slime::spawnWeight(biomeId, slime::Platform::Java);
            };

            const int64_t t0 = nowMsSteady();
            slime::MultiFarmResult r = slime::planMultiFarm(opt);
            const int64_t elapsed = nowMsSteady() - t0;

            int64_t scaled = r.ok && !r.best.empty() ? r.best.front().scoreScaled : 0;
            int portals = r.ok && !r.best.empty() ? static_cast<int>(r.best.front().portals.size()) : 0;
            int tools = r.ok && !r.best.empty() ? static_cast<int>(r.best.front().tools.size()) : 0;
            const char* err = r.error.empty() ? "-" : r.error.c_str();
            std::printf("[MF] rep=%d mode=%s half=%d scatter=%d K=%d budget_ms=%lld elapsed_ms=%lld "
                        "ok=%d complete=%d cancelled=%d score=%.6f scaled=%lld portals=%d tools=%d "
                        "ties=%zu err=%s\n",
                        rep, modeName(opt.mode), searchHalf, scatterHalf, portalCount,
                        static_cast<long long>(budget), static_cast<long long>(elapsed),
                        r.ok ? 1 : 0, r.complete ? 1 : 0, r.cancelled ? 1 : 0,
                        r.ok && !r.best.empty() ? r.best.front().score : 0.0,
                        static_cast<long long>(scaled), portals, tools, r.best.size(), err);
            std::fflush(stdout);
        }
    }
    return 0;
}
