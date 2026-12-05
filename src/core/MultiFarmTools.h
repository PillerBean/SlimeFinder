#pragma once

// v3.15.2：多人农场挂机点（工具人）模型与后处理优化器。
//
// 游戏机制（Java 版，史莱姆区块刷怪；本模块只模拟刷怪区块口径，不模拟沼泽地表刷怪）：
// - 史莱姆只在「刷怪位置 y < 40」的史莱姆区块生成，与光照/天气无关（1.18+ 世界下限 -64，
//   旧版下限 0；两种版本 Y=39 都是合法的刷怪高度，因此自动挂机 Y 统一取 39）。
// - 自然刷怪要求：目标区块中心与玩家水平距离 ≤128；刷怪位置在玩家 128 格球形范围内；
//   任何玩家 24 格球形范围内不能刷怪（多玩家时禁刷区取并集，且对全部玩家全局生效）。
// - 挂机点（工具人）Y 自动取刷怪带上沿 39：既在可刷怪高度，又允许纯空中平台（无需实心地面）。
//
// 有效覆盖：窗口并集 ∩ 史莱姆区块 ∩ 权重>0 的 1×1 目标格中，
//   「被至少一个挂机点的 128 球激活」且「不在任何挂机点的 24 格禁刷球内」的部分。
// 默认假设刷怪平台层与挂机点同层（spawnPlaneY 跟随 toolY）；若把刷怪平台建在别的 Y，可单独
// 指定 spawnPlaneY，此时按 3D 欧氏距离（含 Y 差）重算激活/禁刷半径：
//   水平激活半径 = sqrt(128² − ΔY²)，水平禁刷半径 = sqrt(24² − ΔY²)（|ΔY| 超限则为 0）。
// 因此当 |ΔY| > 24 时，挂机点不再压制该层的刷怪（但激活半径会略小）。
//
// 本模块 Qt 无关，精确档、快速全图档与单元测试共用。

#include <array>
#include <atomic>
#include <cstdint>
#include <vector>

namespace slime {

struct MultiFarmTool {
    int x = 0;
    int y = 0;
    int z = 0;
};

// Java 史莱姆区块「刷怪位置」Y 范围（含端点）：1.18+ 为 [-64, 39]，旧版为 [0, 39]。
struct MultiFarmSpawnBand {
    int minY = -64;
    int maxY = 39;

    bool contains(int y) const { return y >= minY && y <= maxY; }
};

// 单个 16×16 区块内的目标区域：窗口并集 ∩ 史莱姆区块 ∩ 权重>0 的 1×1 格。
// blocks 为位掩码：bit(lz*16+lx) 表示区块内 (lx, lz) 格是目标格；word 下标 lz>>2。
struct MultiFarmToolChunk {
    int cx = 0;
    int cz = 0;
    int64_t weightScaled = 0;  // 每 1×1 目标格权重（权重 ×1e9 定点）
    std::array<uint64_t, 4> blocks{ 0, 0, 0, 0 };
};

struct MultiFarmToolOptions {
    // 自动挂机 Y：true 时取刷怪带上沿（默认 39）；false 时使用 opts.toolY（钳制到刷怪带）。
    bool autoToolY = true;
    int toolY = 39;
    // 刷怪平台层：true 时跟随解析后的挂机 Y（同层农场）；false 时使用 opts.spawnPlaneY。
    bool autoSpawnPlaneY = true;
    int spawnPlaneY = 39;
    MultiFarmSpawnBand band{};
    // 原版机制常量：128 格激活球、24 格禁刷球。
    int activationRadius = 128;
    int suppressionRadius = 24;
    // 规模保护（超出后输出近似结果并置 coverage.exact=false）。
    int maxTools = 1024;
    size_t maxCandidates = 6000;
    size_t maxTargetChunks = 20000;
    size_t maxEntries = 1200000;
    std::atomic<bool>* cancel = nullptr;
};

struct MultiFarmToolCoverage {
    bool exact = true;                  // false = 规模超限，优化/统计按近似处理
    int spawnPlaneY = 39;               // 有效覆盖评估的刷怪平台层 Y
    int toolY = 39;                     // 实际使用的挂机点 Y
    int64_t rawScoreScaled = 0;         // 窗口并集 ∩ 史莱姆 ∩ 权重>0（与 plan.scoreScaled 同口径）
    int64_t activatedScoreScaled = 0;   // 被至少一个 128 球激活
    int64_t suppressedScoreScaled = 0;  // 已激活但被任一 24 球禁刷（本模型下的真实损失）
    int64_t effectiveScoreScaled = 0;   // 激活且未被禁刷 = activated − suppressed
    int64_t unactivatedScoreScaled = 0; // 窗口内但未被任何 128 球激活 = raw − activated
    int64_t rawBlocks = 0;
    int64_t activatedBlocks = 0;
    int64_t suppressedBlocks = 0;
    int64_t effectiveBlocks = 0;
    int64_t unactivatedBlocks = 0;
    int toolCount = 0;

    // 恒等式：raw = effective + suppressed + unactivated。
    bool consistent() const
    {
        return effectiveScoreScaled + suppressedScoreScaled + unactivatedScoreScaled ==
                   rawScoreScaled &&
               effectiveBlocks + suppressedBlocks + unactivatedBlocks == rawBlocks;
    }
};

struct MultiFarmToolBuildResult {
    std::vector<MultiFarmTool> tools;
    MultiFarmToolCoverage coverage;
};

// 解析挂机点 Y：autoToolY=true → 刷怪带上沿（默认 39，钳制进 band）；否则钳制 opts.toolY。
int resolveMultiFarmToolY(const MultiFarmToolOptions& opts);

// 解析刷怪平台层 Y：autoSpawnPlaneY=true → 同挂机点层；否则钳制 opts.spawnPlaneY。
int resolveMultiFarmSpawnPlaneY(const MultiFarmToolOptions& opts, int resolvedToolY);

// 评估给定挂机点集合的有效覆盖。块级精确（含 3D 球体与区块中心水平 128 规则），确定性。
MultiFarmToolCoverage evaluateMultiFarmToolCoverage(const std::vector<MultiFarmToolChunk>& chunks,
                                                    const std::vector<MultiFarmTool>& tools,
                                                    const MultiFarmToolOptions& opts);

// 后处理优化器：为给定窗口并集目标放置（近似最优）挂机点，最大化有效覆盖。
// - 候选位置：目标外扩 128 格范围内的 16 格网格（规模超限时自动加粗）；
// - 贪心：每步选「新增激活加权面积 − 新增 24 球禁刷损失」最大的位置，直到全部目标激活或
//   没有正收益位置；
// - 收尾：逐点删除冗余挂机点（删除后有效覆盖不降低则接受）。
// 结果确定（同输入同输出）、可取消、规模有界；不保证全局最优（报告 coverage.exact）。
MultiFarmToolBuildResult buildMultiFarmTools(const std::vector<MultiFarmToolChunk>& chunks,
                                             const MultiFarmToolOptions& opts);

} // namespace slime
