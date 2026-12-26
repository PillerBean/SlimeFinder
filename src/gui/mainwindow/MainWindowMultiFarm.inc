// v3.15.0：多人农场（极限模式）GUI 接入。
// 核心 planMultiFarm 在后台线程运行；取消/超时由核心保证返回当前已知最优。
//
// v3.15.2（UI 需求 2/3）：
//   * 输入单位改为「主世界区块 / 地狱格 / 小时」，本文件负责换算到核心使用的
//     「主世界方块 / 毫秒」；核心接口（MultiFarmOptions）一个字节都不用改。
//   * 多人农场运行期间把阶段/进度/已用时/最近最优写进右下角「过程 · 进度」流水，
//     所有面板写入都经 QMetaObject 队列回到 GUI 线程，并按 500ms 限速。
//   * 旧版本从未把多人农场输入写进 config.json（见 MainWindowConfig.inc 的盘点），
//     因此本次单位变更不存在「旧值被误读」的持久化迁移：每次启动都是新单位的安全默认值。

#include "core/BiomeMap.h"
#include "core/MultiFarmPlanner.h"
#include "core/SpawnWeights.h"

#include <QDateTime>
#include <QTime>

#include <algorithm>
#include <cmath>
#include <exception>
#include <QMetaObject>
#include <QPointer>
#include <QStringList>

#include <memory>

namespace {
// v3.15.2（UI 需求 2）：输入单位 → 核心内部单位。
//   搜索中心 / 搜索范围：主世界区块 → 主世界方块（×16）；
//   收集范围：地狱格 → 主世界方块（×8，Nether 1 格 = Overworld 8 方块）；
//   时间预算：小时 → 毫秒（×3,600,000），支持小数（0.5 / 1.5 / 8.0 …）。
constexpr int kMultiBlocksPerOverworldChunk = 16;
constexpr int kMultiOverworldBlocksPerNetherBlock = 8;
constexpr int64_t kMultiMsPerHour = 3600LL * 1000LL;

// v3.15.5（AFK 最小玩家数覆盖，Java 1.18+ 锁定几何）：
//   * 窗口得分（raw）口径不变：群系权重改为在实际平台层 Y=-63 采样（1.18+ 三维群系），
//     搜索/同分/剪枝语义不受本轮影响）；核心只对已接受方案做假人覆盖后处理。
//   * AFK 覆盖几何由核心锁定：平台层 Y0 = 世界最低层 -64 + 1 = -63（目标格所在层），
//     全部假人固定 Y = -38（平台上方 25 格；Δ=25 > 24 格禁刷球半径 ⇒ 平台层无禁刷内孔，
//     128 球与平台层的交是半径 sqrt(128²-25²)≈125.536 的实心圆盘）。
//   * 版本前提：仅 Java 1.18+；更早版本在搜索入口直接拒绝（不启动线程、不消耗预算）。
constexpr int kMultiFarmWeightY = -63;

int multiFarmWeightY()
{
    return kMultiFarmWeightY;
}

int multiFarmCenterXBlocks(int centerChunks)
{
    return centerChunks * kMultiBlocksPerOverworldChunk;
}
int multiFarmCenterZBlocks(int centerChunks)
{
    return centerChunks * kMultiBlocksPerOverworldChunk;
}
int multiFarmSearchHalfBlocks(int searchHalfChunks)
{
    return searchHalfChunks * kMultiBlocksPerOverworldChunk;
}
int multiFarmScatterHalfBlocks(int scatterHalfNether)
{
    return scatterHalfNether * kMultiOverworldBlocksPerNetherBlock;
}

QString multiFarmBudgetText(bool infinite, double hours)
{
    if (infinite) return slime::ui::t("ui.multiFarm.infinite");
    return slime::ui::t("ui.multiFarm.hoursValue").arg(hours, 0, 'f', 2);
}

// v3.15.5（AFK 最小玩家数覆盖）：核心后处理结果的用户可见摘要。
// 口径（Java 1.18+ 锁定几何，平台 Y=-63 / 假人 Y=-38）：
//   * 硬约束 = 完整覆盖：全部目标格「被 ≥1 个激活圆盘覆盖」且「不在任何 24 禁刷圆盘内」；
//   * 主目标 = 近似最少假人数；次目标 = 圆盘内非目标格/重叠（局部改进，不保证全局最优）；
//   * exact=false 表示目标规模超限时放置/统计按抽样近似。
QStringList multiFarmCoverageLines(const MultiFarmPlan& plan)
{
    QStringList lines;
    const MultiFarmToolCoverage& cov = plan.coverage;
    lines << slime::ui::t("ui.multiFarm.result.coverage")
                 .arg(cov.complete ? slime::ui::t("ui.multiFarm.result.yes")
                                   : slime::ui::t("ui.multiFarm.result.no"))
                 .arg(static_cast<qlonglong>(cov.effectiveBlocks))
                 .arg(static_cast<qlonglong>(cov.rawBlocks))
                 .arg(static_cast<qlonglong>(cov.uncoveredBlocks))
                 .arg(static_cast<qlonglong>(cov.suppressedBlocks));
    lines << slime::ui::t("ui.multiFarm.result.coverageTools")
                 .arg(cov.toolCount)
                 .arg(cov.diskRadius, 0, 'f', 3)
                 .arg(cov.exact ? slime::ui::t("ui.multiFarm.result.yes")
                                : slime::ui::t("ui.multiFarm.result.no"));
    if (!cov.complete) lines << slime::ui::t("ui.multiFarm.result.coverageIncomplete");
    return lines;
}

QString multiFarmInterimText(const MultiFarmPlan& plan, int centerX, int centerZ, int searchHalf,
                             int64_t elapsedMs)
{
    QStringList lines;
    lines << slime::ui::t("ui.multiFarm.result.interimTitle");
    lines << slime::ui::t("ui.multiFarm.result.elapsed")
                 .arg(static_cast<double>(elapsedMs) / 1000.0, 0, 'f', 1);
    lines << slime::ui::t("ui.multiFarm.result.score").arg(plan.score, 0, 'f', 6);
    // v3.15.5（AFK 最小玩家数覆盖）：完整覆盖/未覆盖/禁刷违规/假人数摘要。
    lines << multiFarmCoverageLines(plan);
    lines << slime::ui::t("ui.multiFarm.result.searchCenter")
                 .arg(centerX)
                 .arg(centerZ)
                 .arg(searchHalf);
    lines << slime::ui::t("ui.multiFarm.result.smallRect")
                 .arg(plan.smallMinX)
                 .arg(plan.smallMaxX)
                 .arg(plan.smallMinZ)
                 .arg(plan.smallMaxZ);
    lines << slime::ui::t("ui.multiFarm.result.portalCount").arg(plan.portals.size());
    lines << slime::ui::t("ui.multiFarm.result.portalsHeader");
    for (size_t i = 0; i < plan.portals.size(); ++i) {
        const auto& p = plan.portals[i];
        lines << slime::ui::t("ui.multiFarm.result.portalLine")
                     .arg(i + 1)
                     .arg(p.netherX)
                     .arg(p.netherZ)
                     .arg(p.overX)
                     .arg(p.overZ);
    }
    lines << slime::ui::t("ui.multiFarm.result.toolsHeader").arg(plan.tools.size());
    for (size_t i = 0; i < plan.tools.size() && i < 20; ++i) {
        const auto& t = plan.tools[i];
        lines << slime::ui::t("ui.multiFarm.result.toolLine").arg(i + 1).arg(t.x).arg(t.y).arg(t.z);
    }
    lines << slime::ui::t("ui.multiFarm.result.interimNote");
    return lines.join(QLatin1Char('\n'));
}

void applyMultiFarmOverlay(MapPreviewWidget* map, const MultiFarmPlan& plan, int centerX, int centerZ,
                           int searchHalf)
{
    if (!map) return;
    MapPreviewWidget::MultiFarmOverlay overlay;
    overlay.active = true;
    overlay.bigRect = QRect(centerX - searchHalf, centerZ - searchHalf, 2 * searchHalf, 2 * searchHalf);
    overlay.smallRect = QRect(plan.smallMinX, plan.smallMinZ,
                              plan.smallMaxX - plan.smallMinX, plan.smallMaxZ - plan.smallMinZ);
    // v3.15.2：窗口矩形仍逐个传给地图控件（并集边界由控件在 setMultiFarmOverlay 里提取）。
    for (const auto& w : plan.windows)
        overlay.windows.emplace_back(w.minX, w.minZ, w.maxX - w.minX + 1, w.maxZ - w.minZ + 1);
    for (const auto& p : plan.portals) overlay.portalCenters.emplace_back(p.overX, p.overZ);
    for (const auto& t : plan.tools) overlay.tools.emplace_back(t.x, t.z);
    map->setMultiFarmOverlay(overlay);
}

QString multiFarmModeText(int modeValue)
{
    return modeValue == static_cast<int>(slime::MultiFarmSearchMode::FastFullMap)
               ? slime::ui::t("ui.multiFarm.mode.fast")
               : slime::ui::t("ui.multiFarm.mode.exhaustive");
}

// v3.15.2（sim-upper）：模拟上界面板的数值格式。分数按 2 位小数显示（score 口径），
// 百分比按 2 位小数显示；比值允许 > 100%，不做钳制（模型口径超出时会显示警告行）。
QString multiFarmSimNum(double v)
{
    if (!std::isfinite(v)) return slime::ui::t("ui.multiFarm.sim.dash");
    return QString::number(v, 'f', 2);
}

QString multiFarmSimDash()
{
    return slime::ui::t("ui.multiFarm.sim.dash");
}
} // namespace

// v3.15.2（UI 需求 3）：多人农场进度写进右下角「过程 · 进度」流水。
//   * 只在 GUI 线程调用（worker 回调先经 QMetaObject::invokeMethod 排队回来）；
//   * 进度行按墙钟 500ms 限速（与任务 elapsedMs 解耦，回调乱序也不会把后续行全部吞掉；
//     且第一行进度一定落盘，短搜索也能看到实时反馈）；
//   * force=true 用于开始/结束/取消/最优更新等关键节点，不占用进度节流窗口。
void MainWindow::appendMultiFarmStreamLine(const QString& line, int64_t elapsedMs, bool force)
{
    if (!m_progressStream) return;
    (void)elapsedMs;   // 任务已用时不参与节流（仅由调用方拼进文本）；保留参数便于日志/后续扩展
    const int64_t now = QDateTime::currentMSecsSinceEpoch();
    if (!force) {
        if (m_multiStreamLastMs > 0 && now - m_multiStreamLastMs < 500) return;
        m_multiStreamLastMs = now;
    }
    m_progressStream->appendRawLine(QStringLiteral("[%1] %2")
                                        .arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss")),
                                             line));
}

// ---------------------------------------------------------------------------
// v3.15.2（sim-upper）：多人农场「模拟上界」面板与状态机（全部在 GUI 线程执行）。
//
// 语义（用户可见文案一律写「模拟上界」）：
//   搜完整个区域时，只有 q 概率实际存在达到该模拟上界的优质结果；
//   这是统计模拟参考，不是严格数学上界，也不是已标定的真实概率。
// 实现：q 在搜索开始时快照；搜索中样本数 ≥64 且 stddev>0 时用逐评估位置得分统计冻结一次 U，
//       之后只刷新「当前最优/模拟上界」与「较上次最优」；结束时若尚未冻结，用最终统计补算。
// 参数/q 在空闲时变化 → invalidateMultiFarmSimulation() 把面板清成「—」，避免展示过期模拟。
// ---------------------------------------------------------------------------

void MainWindow::invalidateMultiFarmSimulation()
{
    // 空闲/参数变化：丢掉旧模拟结果（不保留过期百分比），但保留「模拟 · 未标定」徽标本身。
    m_multiSim = MultiFarmSimState{};
    updateMultiFarmSimulationLabels();
}

void MainWindow::resetMultiFarmSimulationForSearch(int64_t candidateCount, double probability)
{
    m_multiSim = MultiFarmSimState{};
    m_multiSim.candidateCount = candidateCount;
    m_multiSim.q = (probability > 0.0 && probability < 1.0) ? probability : 0.05;
    updateMultiFarmSimulationLabels();
}

void MainWindow::updateMultiFarmSimulationLabels()
{
    if (!m_w) return;
    const double best = static_cast<double>(m_multiSim.currentBestScaled) / 1e9;
    const bool hasUpper = m_multiSim.has && m_multiSim.upperScore > 0.0 && std::isfinite(m_multiSim.upperScore);

    if (m_w->multiSimUpper) {
        const QString text = hasUpper ? multiFarmSimNum(m_multiSim.upperScore) : multiFarmSimDash();
        m_w->multiSimUpper->setText(slime::ui::t("ui.multiFarm.sim.upper").arg(text));
    }

    const bool hasRatio = hasUpper && m_multiSim.hasBest && best >= 0.0;
    const double ratioPct = hasRatio ? best / m_multiSim.upperScore * 100.0 : 0.0;
    if (m_w->multiSimRatio) {
        const QString text = hasRatio ? multiFarmSimNum(ratioPct) : multiFarmSimDash();
        m_w->multiSimRatio->setText(slime::ui::t("ui.multiFarm.sim.ratio").arg(text));
    }
    if (m_w->multiSimRatioBar) {
        // 进度条是 0–100%（0.1% 精度）；ratio>100% 时钉在满格，但文字仍显示真实 >100% 数值。
        int permille = 0;
        if (hasRatio) {
            const double clamped = (std::min)(100.0, (std::max)(0.0, ratioPct));
            permille = static_cast<int>(std::llround(clamped * 10.0));
        }
        m_w->multiSimRatioBar->setValue(std::clamp(permille, 0, 1000));
    }

    if (m_w->multiSimPrevious) {
        const QString text = (m_multiSim.hasBest && !m_multiSim.improvement.isEmpty())
                                 ? m_multiSim.improvement
                                 : multiFarmSimDash();
        m_w->multiSimPrevious->setText(slime::ui::t("ui.multiFarm.sim.previous").arg(text));
    }

    if (m_w->multiSimGap) {
        if (hasUpper) {
            // 剩余差距 = 模拟上界 - 当前最优；模型口径超出（U<=best）时按物理意义显示 0 差距，
            // 同时由下面的警告行明确「模拟口径超出，需标定」（比值文字不被钳制）。
            const double gapPts = (std::max)(0.0, m_multiSim.upperScore - best);
            const double gapPct = m_multiSim.upperScore > 0.0
                                      ? (std::max)(0.0, (m_multiSim.upperScore - best) /
                                                            m_multiSim.upperScore * 100.0)
                                      : 0.0;
            m_w->multiSimGap->setText(
                slime::ui::t("ui.multiFarm.sim.gap").arg(multiFarmSimNum(gapPct)).arg(
                    multiFarmSimNum(gapPts)));
        } else {
            m_w->multiSimGap->setText(slime::ui::t("ui.multiFarm.sim.gapEmpty"));
        }
    }

    m_multiSim.warning = hasRatio && ratioPct > 100.0;
    if (m_w->multiSimWarning) m_w->multiSimWarning->setVisible(m_multiSim.warning);

    // 徽标/模型说明始终存在：明确「模拟 · 未标定」，不冒充严格数学上界或已校准概率。
    if (m_w->multiSimModel) m_w->multiSimModel->setText(slime::ui::t("ui.multiFarm.sim.model"));
}

void MainWindow::observeMultiFarmBestForSim(int64_t bestScoreScaled)
{
    if (bestScoreScaled < 0) return;
    if (!m_multiSim.hasBest) {
        m_multiSim.hasBest = true;
        m_multiSim.currentBestScaled = bestScoreScaled;
        m_multiSim.improvement = slime::ui::t("ui.multiFarm.sim.first");
    } else if (bestScoreScaled > m_multiSim.currentBestScaled) {
        const int64_t previous = m_multiSim.currentBestScaled;
        const double prevScore = static_cast<double>(previous) / 1e9;
        const double newScore = static_cast<double>(bestScoreScaled) / 1e9;
        const double pct = prevScore > 0.0 ? (newScore - prevScore) / prevScore * 100.0 : 0.0;
        m_multiSim.previousBestScaled = previous;
        m_multiSim.currentBestScaled = bestScoreScaled;
        m_multiSim.improvement = slime::ui::t("ui.multiFarm.sim.improvement")
                                     .arg(multiFarmSimNum(pct))
                                     .arg(multiFarmSimNum(newScore - prevScore));
    } else if (bestScoreScaled == m_multiSim.currentBestScaled && m_multiSim.hasBest) {
        // 防御性：核心 onBest 目前只在严格更高时回调；若未来以「同分方案」为事件，
        // 也必须在界面上标成「同分」而不是伪造提升。
        m_multiSim.improvement = slime::ui::t("ui.multiFarm.sim.tie");
    } else {
        return;   // 过期的更小最优（回调乱序）不覆盖当前值
    }
    updateMultiFarmSimulationLabels();
}

void MainWindow::freezeMultiFarmSimulation(const MultiFarmProgress& progress)
{
    if (m_multiSim.frozen) return;
    if (progress.sampleCount < 64) return;
    if (!(progress.sampleStddev > 0.0)) return;
    const auto sim = slime::simulateMultiFarmUpperBound(
        m_multiSim.q, m_multiSim.candidateCount, progress.sampleCount,
        progress.sampleMean / 1e9, progress.sampleStddev / 1e9,
        static_cast<double>((std::max)(progress.bestScore, m_multiSim.currentBestScaled)) / 1e9);
    if (!sim.ok) return;   // 样本/输入暂不可用：继续等待后续 progress
    m_multiSim.has = true;
    m_multiSim.frozen = true;
    m_multiSim.upperScore = sim.upperScore;
    m_multiSim.mean = sim.mean;
    m_multiSim.stddev = sim.stddev;
    m_multiSim.sampleCount = sim.sampleCount;
    if (progress.bestScore > m_multiSim.currentBestScaled)
        observeMultiFarmBestForSim(progress.bestScore);
    updateMultiFarmSimulationLabels();
}

void MainWindow::finishMultiFarmSimulation(const MultiFarmResult& result, int64_t finalBestScaled)
{
    if (!m_w) return;
    const int64_t finalBest = (std::max)(finalBestScaled > 0 ? finalBestScaled : 0,
                                         m_multiSim.currentBestScaled);
    // 结束兜底：搜索太短（还没到 64 样本）时用最终统计补算一次模拟上界。
    if (!m_multiSim.frozen && result.ok && result.scoreStats.sampleCount >= 2 &&
        result.scoreStats.stddev() > 0.0 && m_multiSim.candidateCount > 0) {
        const auto sim = slime::simulateMultiFarmUpperBound(
            m_multiSim.q, m_multiSim.candidateCount, result.scoreStats.sampleCount,
            result.scoreStats.mean / 1e9, result.scoreStats.stddev() / 1e9,
            static_cast<double>(finalBest) / 1e9);
        if (sim.ok) {
            m_multiSim.has = true;
            m_multiSim.frozen = true;
            m_multiSim.upperScore = sim.upperScore;
            m_multiSim.mean = sim.mean;
            m_multiSim.stddev = sim.stddev;
            m_multiSim.sampleCount = sim.sampleCount;
        }
    }
    if (finalBest > 0 && (!m_multiSim.hasBest || finalBest > m_multiSim.currentBestScaled))
        observeMultiFarmBestForSim(finalBest);
    updateMultiFarmSimulationLabels();
}

void MainWindow::appendMultiFarmSimStreamLine(const QString& line, int64_t elapsedMs, bool force)
{
    if (!m_progressStream) return;
    (void)elapsedMs;
    const int64_t now = QDateTime::currentMSecsSinceEpoch();
    if (!force) {
        // 与进度流水一样按 500ms 墙钟限速，但使用独立时间戳：新最优不能把进度行的
        // 节流窗口挤掉，反过来也一样。
        if (m_multiSim.lastStreamMs > 0 && now - m_multiSim.lastStreamMs < 500) return;
        m_multiSim.lastStreamMs = now;
    }
    m_progressStream->appendRawLine(QStringLiteral("[%1] %2")
                                        .arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss")),
                                             line));
}

void MainWindow::updateMultiFarmEstimate()
{
    if (!m_w || !m_w->multiEstimate || !m_w->multiSearchHalf || !m_w->multiScatterHalf ||
        !m_w->multiPortalCount) {
        return;
    }
    // v3.15.2：控件单位是「主世界区块 / 地狱格」，核心估计函数吃「主世界方块」，先换算。
    const int searchHalf = multiFarmSearchHalfBlocks(m_w->multiSearchHalf->value());
    const int scatterHalf = multiFarmScatterHalfBlocks(m_w->multiScatterHalf->value());
    const int portalCount = m_w->multiPortalCount->value();
    // v3.15.x：预计耗时标签要反映当前选择的算法档位。
    const slime::MultiFarmSearchMode mode =
        m_w->multiMode
            ? static_cast<slime::MultiFarmSearchMode>(m_w->multiMode->currentData().toInt())
            : slime::MultiFarmSearchMode::Exhaustive;
    if (searchHalf <= 0 || scatterHalf <= 0 || scatterHalf > searchHalf) {
        m_w->multiEstimate->setText(slime::ui::t("ui.multiFarm.badHalves"));
        return;
    }
    const int64_t budgetMsForEstimate =
        (m_w->multiInfiniteTime && m_w->multiInfiniteTime->isChecked())
            ? 0LL
            : static_cast<int64_t>(std::llround(
                  (m_w->multiTimeHours ? m_w->multiTimeHours->value() : 0.5) * kMultiMsPerHour));
    const int threadsForEstimate = m_w->threads ? m_w->threads->value() : 0;
    const slime::MultiFarmEstimate est =
        slime::estimateMultiFarmTime(searchHalf, scatterHalf, portalCount, mode,
                                     threadsForEstimate, budgetMsForEstimate);
    if (!est.ok) {
        m_w->multiEstimate->setText(slime::ui::t("ui.multiFarm.badHalves"));
        return;
    }
    // v3.15.2：时间单位改成小时后，估计文本同时给「秒」与「小时」，方便对照时间预算输入框。
    QString text = slime::ui::t("ui.multiFarm.estimate")
                       .arg(est.seconds, 0, 'f', 1)
                       .arg(est.seconds / 3600.0, 0, 'f', 2)
                       .arg(est.smallSquareCount)
                       .arg(est.lowSeconds, 0, 'f', 1)
                       .arg(est.highSeconds, 0, 'f', 1);
    if (mode == slime::MultiFarmSearchMode::FastFullMap)
        text += slime::ui::t("ui.multiFarm.estimateFast").arg(est.smallSquareCount);
    m_w->multiEstimate->setText(text);
}

void MainWindow::runMultiFarmSearch()
{
    if (m_multiFarmSearching || m_running) {
        // v3.15.4（i18n）：多人农场结果/状态文案全部走语言包。
        setStatus(slime::ui::t("ui.multiFarm.alreadyRunning"));
        return;
    }
    if (!m_w || !m_w->javaRadio || !m_w->javaRadio->isChecked()) {
        addFeedback(1, slime::ui::t("ui.multiFarm.onlyJava"));
        return;
    }
    // v3.15.5（AFK 最小玩家数覆盖）：锁定 Java 1.18+ 几何（世界最低层 -64 → 平台 Y=-63、
    // 假人 Y=-38）。更低版本在搜索入口直接拒绝：不启动后台线程、不消耗时间预算。
    if (!slime::isJavaVersion118OrLater(m_mapJavaVersionId)) {
        addFeedback(1, slime::ui::t("ui.multiFarm.onlyJava118")
                            .arg(QString::fromUtf8(
                                slime::BiomeMap::labelForVersionId(m_mapJavaVersionId))));
        updateStartEnabled();
        return;
    }
    if (!m_w->multiCenterX || !m_w->multiCenterZ || !m_w->multiSearchHalf ||
        !m_w->multiScatterHalf || !m_w->multiPortalCount || !m_w->multiTimeHours) {
        return;
    }
    int64_t seed = 0;
    if (!m_w->seedEdit ||
        !parseSeedForVersion(m_w->seedEdit->text(), slime::Version::Java, &seed)) {
        addFeedback(1, slime::ui::t("ui.multiFarm.seedRequired"));
        return;
    }
    // v3.15.2（UI 需求 2）：UI 单位 → 内部单位。
    const int centerChunkX = m_w->multiCenterX->value();
    const int centerChunkZ = m_w->multiCenterZ->value();
    const int searchHalfChunks = m_w->multiSearchHalf->value();
    const int scatterHalfNether = m_w->multiScatterHalf->value();
    const int centerX = centerChunkX * kMultiBlocksPerOverworldChunk;
    const int centerZ = centerChunkZ * kMultiBlocksPerOverworldChunk;
    const int searchHalf = searchHalfChunks * kMultiBlocksPerOverworldChunk;
    const int scatterHalf = scatterHalfNether * kMultiOverworldBlocksPerNetherBlock;
    const int portalCount = m_w->multiPortalCount->value();
    if (scatterHalf <= 0 || scatterHalf > searchHalf) {
        addFeedback(1, slime::ui::t("ui.multiFarm.badHalves"));
        return;
    }
    // v3.15.2（审计修复）：lattice² 在大收集范围下超过 32 位会溢出（UB），用 64 位比较。
    const int64_t lattice = (2 * static_cast<int64_t>(scatterHalf)) / 8 + 1;
    if (portalCount <= 0 || static_cast<int64_t>(portalCount) > lattice * lattice) {
        addFeedback(1, slime::ui::t("ui.multiFarm.tooManyPoints"));
        return;
    }
    const bool infiniteTime = m_w->multiInfiniteTime && m_w->multiInfiniteTime->isChecked();
    const double budgetHours = m_w->multiTimeHours->value();
    const int64_t budgetMs =
        infiniteTime ? 0LL : static_cast<int64_t>(std::llround(budgetHours * kMultiMsPerHour));
    if (!infiniteTime && budgetMs <= 0) {
        addFeedback(1, slime::ui::t("ui.multiFarm.badBudget"));
        return;
    }
    const QString budgetText = multiFarmBudgetText(infiniteTime, budgetHours);
    // v3.15.x（perf-multi-farm）：算法档位（全量精确 / 快速全图）。
    const slime::MultiFarmSearchMode searchMode =
        m_w->multiMode
            ? static_cast<slime::MultiFarmSearchMode>(m_w->multiMode->currentData().toInt())
            : slime::MultiFarmSearchMode::Exhaustive;
    const bool fastMode = searchMode == slime::MultiFarmSearchMode::FastFullMap;
    // v3.15.x（perf-multi-farm）：位置评估线程数沿用「执行设置」里的线程数控件（0=自动）。
    const int workerThreads =
        (m_w->threads && m_w->threads->value() > 0) ? m_w->threads->value() : 0;
    const int mapVersionId = m_mapJavaVersionId;
    const slime::WorldGenOptions multiWorldGen =
        slime::isWorldGenSupportedForVersion(mapVersionId, m_worldGen.type)
            ? m_worldGen : slime::WorldGenOptions{};
    // v3.15.5（AFK 最小玩家数覆盖）：窗口得分 raw 口径不变 —— 群系权重在平台层 Y=-63
    // 采样；假人覆盖由核心按锁定几何（平台 -63 / 假人 -38）后处理，不影响窗口得分。
    const int weightY = multiFarmWeightY();

    // v3.15.3（用户反馈：GPU 已启用但多人农场没用上）：只要复选框勾选就确保探测一次；
    //   上次检测失败时强制重试（不再让偶发失败把本次会话永久固定在「不可用」）。
    // v3.15.4（GPU 开关审计）：判定统一走 gpuAccelerationEnabled()/gpuScanForNewRun()；
    //   「先勾选探测成功、再取消勾选」后不得再注入 GPU。
    // v3.15.5（fast-gpu）：快速全图档现在也有真实 GPU 路径（中等范围走 GPU 窗口得分表；
    //   全图局部模式走 GPU 稠密局部瓦片），因此同样注入 GpuScan；是否实际使用由核心按
    //   数据规模/预算决定，并在结果文本里如实说明。
    const bool gpuOptionEnabled = gpuAccelerationEnabled();
    const bool multiNeedProbe = gpuOptionEnabled && (!m_gpuProbeDone || !m_gpuAvailable);
    if (multiNeedProbe && !m_uiQuiet) {
        setStatus(slime::ui::tr(slime::ui::t("ui.85e816a88b92")));
        QApplication::setOverrideCursor(Qt::WaitCursor);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
    }
    slime::GpuScan* gpu = gpuScanForNewRun();
    if (multiNeedProbe && !m_uiQuiet) QApplication::restoreOverrideCursor();
    Logger::info(std::string("多人农场 GPU 注入：") +
                 (gpu ? (fastMode ? "已传入 GpuScan（快速全图档：GPU 窗口得分表/局部瓦片）"
                                  : "已传入 GpuScan（精确档预取位图/窗口评分）")
                      : (!gpuOptionEnabled ? "GPU 未启用，本次纯 CPU"
                                           : "GPU 已启用但不可用，本次纯 CPU")));
    applyGpuRuntimeTuningEnv();   // v3.15.4：次级 GPU 选项在多人农场任务开始时同样生效

    m_multiFarmCancel.store(false, std::memory_order_relaxed);
    m_multiFarmSearching = true;
    // v3.19.0（strict-backend）：GPU 模式下自检已通过，本次搜索严格 GPU；注入即为 GPU 模式。
    m_activeSearchUsesGpu = (gpu != nullptr);
    m_exactProgress = 0.0;
    m_exactProgressValid = false;
    m_multiStreamLastMs = 0;
    clearResultsForNewSearch();
    setRunningUi(true);
    // v3.18.5：结果卡/报告/地图联动使用发起搜索时的参数快照，而不是完成时的表单值。
    // 注意 setRunningUi(true) 内部还会调用一次 clearResultsForNewSearch()，所以快照必须在其后写。
    m_multiResultState = QStringLiteral("running");
    m_multiResultCenterX = centerX;
    m_multiResultCenterZ = centerZ;
    m_multiResultSearchHalf = searchHalf;
    m_multiResultScatterHalf = scatterHalf;
    m_multiResultPortalCount = portalCount;
    m_multiResultSearchMode = static_cast<int>(searchMode);
    m_multiResultWorldGenType = static_cast<int>(m_worldGen.type);
    m_multiResultSingleBiomeId = m_worldGen.singleBiomeId;
    m_multiResultElapsedMs = 0;
    // v3.15.2（sim-upper）：搜索开始快照 q；候选数用核心同口径公式（全区域原始位置数）。
    // 注意必须在 setRunningUi(true) 之后：它会再次 clearResultsForNewSearch()（含失效旧模拟）。
    // q 控件随其它输入在下面 setInputsEnabled(false) 一起锁定，搜索中不再变化。
    {
        const double qPercent = m_w->multiSimQ ? m_w->multiSimQ->value() : 5.0;
        const double q = std::clamp(qPercent / 100.0, 0.0001, 0.25);
        resetMultiFarmSimulationForSearch(slime::multiFarmCandidateCount(searchHalf, scatterHalf), q);
    }
    setInputsEnabled(false);
    m_w->cancel->setEnabled(true);
    m_w->progress->setRange(0, 1000);
    m_w->progress->setValue(0);
    m_w->progressInfo->setText(slime::ui::t("ui.multiFarm.preparing"));
    if (m_w->resultTable) m_w->resultTable->hide();
    if (m_w->resultView) {
        m_w->resultView->show();
        // v3.15.4（i18n）：搜索占位正文也走语言包（此前硬编码中文）。
        m_w->resultView->setPlainText(slime::ui::t("ui.multiFarm.result.searching"));
    }
    // v3.15.2（UI 需求 3）：开始节点立刻在「过程 · 进度」留一行，便于确认反馈已接通。
    appendMultiFarmStreamLine(slime::ui::t("ui.multiFarm.streamStart")
                                  .arg(m_w->seedEdit ? m_w->seedEdit->text().trimmed() : QString())
                                  .arg(portalCount)
                                  .arg(centerChunkX)
                                  .arg(centerChunkZ)
                                  .arg(searchHalfChunks)
                                  .arg(scatterHalfNether)
                                  .arg(budgetText)
                                  .arg(multiFarmModeText(m_w->multiMode ? m_w->multiMode->currentData().toInt()
                                                                       : 0)),
                              0, true);
    addFeedback(0, slime::ui::t("ui.multiFarm.feedbackStart")
                       .arg(portalCount)
                       .arg(searchHalfChunks)
                       .arg(scatterHalfNether)
                       .arg(budgetText)
                       .arg(fastMode ? slime::ui::t("ui.multiFarm.mode.fast")
                                     : slime::ui::t("ui.multiFarm.mode.exhaustive")));

    if (m_multiThread.joinable()) {
        m_multiFarmCancel.store(true);
        m_multiThread.join();
    }
    // v3.15.4（i18n）：worker 线程不直接读取语言包；错误文案先在这里（GUI 线程）取好再捕获，
    // 避免将来切换语言与后台线程并发读写文案表。
    const QString biomeInitErrorText = slime::ui::t("ui.multiFarm.error.biomeInit");
    const QString coreErrorText = slime::ui::t("ui.multiFarm.error.coreException");
    m_multiThread = std::thread([this, seed, centerX, centerZ, searchHalf, scatterHalf, portalCount,
                                 budgetMs, workerThreads, searchMode, weightY, mapVersionId, multiWorldGen,
                                 gpu, biomeInitErrorText, coreErrorText]() {
        slime::MultiFarmOptions opt;
        opt.version = slime::Version::Java;
        opt.seed = seed;
        opt.centerX = centerX;
        opt.centerZ = centerZ;
        opt.searchHalf = searchHalf;
        opt.scatterHalf = scatterHalf;
        opt.portalCount = portalCount;
        opt.mode = searchMode;
        opt.threads = workerThreads;
        opt.timeBudgetMs = budgetMs;
        // v3.15.5：版本兜底（GUI 入口已拦截；核心再校验一次 <1.18 直接失败，不消耗预算）。
        opt.javaVersionId = mapVersionId;
        // v3.19.x（strict-biome）：GPU 群系权重网格参数（与 CPU chunkWeight 回调同口径）。
        opt.worldGenType = static_cast<int>(multiWorldGen.type);
        opt.singleBiomeId = multiWorldGen.singleBiomeId;
        opt.weightY = weightY;
        opt.gpu = gpu;
        // v3.19.0（strict-backend）：GPU 模式下自检已通过，规划器不得再回退 CPU。
        opt.gpuRequired = (gpu != nullptr);
        opt.cancel = &m_multiFarmCancel;
        auto biome = std::make_shared<slime::BiomeMap>();
        if (!biome->init(mapVersionId, seed, multiWorldGen)) {
            slime::MultiFarmResult bad;
            bad.ok = false;
            bad.error = biomeInitErrorText.toStdString();
            QMetaObject::invokeMethod(this, [this, bad]() { onMultiFarmFinished(bad); },
                                      Qt::QueuedConnection);
            return;
        }
        opt.isSlimeChunk = [seed](int cx, int cz) {
            return slime::SlimeEngine::isSlimeChunkJava(seed, cx, cz);
        };
        // v3.16.x：三维群系必须按实际平台层 Y=-63 采样，不能用地表/旧刷怪层 39。
        opt.chunkWeight = [biome, weightY](int cx, int cz) -> double {
            const int bx = cx * 16 + 8;
            const int bz = cz * 16 + 8;
            const int biomeId = biome->biomeAtY(bx, weightY, bz, 1);
            if (biomeId < 0) return 0.0;
            return slime::spawnWeight(biomeId, slime::Platform::Java);
        };
        opt.progress = [this](const slime::MultiFarmProgress& mp) {
            const int permille = static_cast<int>(std::clamp(mp.fraction, 0.0, 1.0) * 1000.0);
            QMetaObject::invokeMethod(this, [this, permille, mp]() {
                if (!m_multiFarmSearching) return;
                if (m_w->progress) m_w->progress->setValue(permille);
                const double elapsedSec = static_cast<double>(mp.elapsedMs) / 1000.0;
                const double sinceBestSec = static_cast<double>(mp.sinceBestMs) / 1000.0;
                const double bestScore = static_cast<double>(mp.bestScore) / 1e9;
                if (m_w->progressInfo) {
                    m_w->progressInfo->setText(slime::ui::t("ui.multiFarm.progressInfo")
                                                   .arg(permille / 10.0, 0, 'f', 1)
                                                   .arg(elapsedSec, 0, 'f', 1)
                                                   .arg(bestScore, 0, 'f', 3));
                }
                // 面板行：阶段=搜索中，带进度/已用时/距上次最优/当前最优（500ms 限速）。
                appendMultiFarmStreamLine(slime::ui::t("ui.multiFarm.streamProgress")
                                              .arg(permille / 10.0, 0, 'f', 1)
                                              .arg(elapsedSec, 0, 'f', 1)
                                              .arg(sinceBestSec, 0, 'f', 1)
                                              .arg(bestScore, 0, 'f', 3),
                                          mp.elapsedMs);
                // v3.15.2（sim-upper）：样本足够（≥64 且 stddev>0）后冻结本次搜索的模拟上界。
                // progress 可能先于 onBest 观察到更高最优，冻结时一并更新「当前最优」。
                freezeMultiFarmSimulation(mp);
                if (m_multiSim.frozen && mp.bestScore > m_multiSim.currentBestScaled)
                    observeMultiFarmBestForSim(mp.bestScore);
            }, Qt::QueuedConnection);
        };
        opt.onBest = [this, centerX, centerZ, searchHalf](const slime::MultiFarmPlan& plan,
                                                         int64_t elapsedMs) {
            QMetaObject::invokeMethod(this, [this, plan, elapsedMs, centerX, centerZ, searchHalf]() {
                if (!m_multiFarmSearching) return;
                m_multiPlans.clear();
                m_multiPlans.push_back(plan);
                m_multiResultElapsedMs = elapsedMs;
                if (m_w->resultView) {
                    m_w->resultView->setPlainText(
                        multiFarmInterimText(plan, centerX, centerZ, searchHalf, elapsedMs));
                }
                if (m_resultCountLabel) {
                    m_resultCountLabel->setText(slime::ui::t("ui.multiFarm.countLabelSearching")
                                                    .arg(plan.score, 0, 'f', 3));
                }
                applyMultiFarmOverlay(m_map, plan, centerX, centerZ, searchHalf);
                if (m_map) m_map->refreshNow();
                appendMultiFarmStreamLine(slime::ui::t("ui.multiFarm.streamBest")
                                              .arg(plan.score, 0, 'f', 3)
                                              .arg(plan.portals.size())
                                              .arg(static_cast<double>(elapsedMs) / 1000.0, 0, 'f', 1),
                                          elapsedMs, true);
                // v3.15.2（sim-upper）：「较上次最优」状态机 + 冻结后按新最优刷新比值；
                // 新最优对应的比值/提升写一行独立限速流水（不挤占进度行节流窗口）。
                observeMultiFarmBestForSim(plan.scoreScaled);
                if (m_multiSim.frozen) {
                    const double best = static_cast<double>(m_multiSim.currentBestScaled) / 1e9;
                    const double ratioPct =
                        m_multiSim.upperScore > 0.0 ? best / m_multiSim.upperScore * 100.0 : 0.0;
                    appendMultiFarmSimStreamLine(
                        slime::ui::t("ui.multiFarm.sim.streamBest")
                            .arg(multiFarmSimNum(ratioPct))
                            .arg(m_multiSim.improvement),
                        elapsedMs);
                }
            }, Qt::QueuedConnection);
        };
        slime::MultiFarmResult result;
        try {
            result = slime::planMultiFarm(opt);
        } catch (const std::exception& e) {
            result.ok = false;
            result.error = e.what();
        } catch (...) {
            result.ok = false;
            result.error = coreErrorText.toStdString();
        }
        QMetaObject::invokeMethod(this, [this, result]() { onMultiFarmFinished(result); },
                                  Qt::QueuedConnection);
    });
}

void MainWindow::onMultiFarmFinished(const MultiFarmResult& result)
{
    if (!m_multiFarmSearching) return;   // 关闭/丢弃
    if (m_multiThread.joinable()) m_multiThread.join();
    m_multiFarmSearching = false;
    setRunningUi(false);
    setInputsEnabled(true);
    m_w->cancel->setEnabled(false);
    m_w->progress->setRange(0, 1000);
    m_w->progress->setValue(result.ok ? 1000 : 0);

    // v3.19.0（strict-backend）：失败路径也必须如实镜像 GPU 诊断（请求/使用/阶段原因），
    // 不能因为提前 return 而保留上一次搜索的 m_lastMultiGpu* 旧值。
    m_lastMultiGpuRequested = result.gpuRequested;
    m_lastMultiGpuUsed = result.gpuUsed;
    m_lastMultiGpuScoreUsed = result.gpuScoreUsed;
    m_lastMultiGpuTopKUsed = result.gpuTopKUsed;
    m_lastMultiGpuTopKPositions = result.gpuTopKPositions;
    m_lastMultiGpuTopKPoolEntries = result.gpuTopKPoolEntries;
    m_lastMultiGpuWeightUsed = result.gpuWeightUsed;
    m_lastMultiGpuWeightCells = result.gpuWeightCells;
    m_lastMultiGpuLocalUsed = result.gpuLocalSearchUsed;
    m_lastMultiGpuLocalPositions = result.gpuLocalSearchPositions;
    m_lastMultiGpuFastEvalUsed = result.gpuFastEvalUsed;
    m_lastMultiGpuFastEvalPositions = result.gpuFastEvalPositions;
    m_lastMultiGpuBitmapCells = result.gpuBitmapCells;
    m_lastMultiGpuScoreCandidates = result.gpuScoreCandidates;
    m_lastMultiGpuTierFast =
        m_w->multiMode &&
        static_cast<slime::MultiFarmSearchMode>(m_w->multiMode->currentData().toInt()) ==
            slime::MultiFarmSearchMode::FastFullMap;
    m_lastMultiGpuSkipReason.clear();
    if (!result.gpuBitmapSkipReason.empty())
        m_lastMultiGpuSkipReason = QString::fromStdString(result.gpuBitmapSkipReason);
    if (!result.gpuScoreSkipReason.empty()) {
        if (!m_lastMultiGpuSkipReason.isEmpty()) m_lastMultiGpuSkipReason += QStringLiteral("; ");
        m_lastMultiGpuSkipReason += QString::fromStdString(result.gpuScoreSkipReason);
    }
    if (!result.gpuTopKSkipReason.empty()) {
        if (!m_lastMultiGpuSkipReason.isEmpty()) m_lastMultiGpuSkipReason += QStringLiteral("; ");
        m_lastMultiGpuSkipReason += QString::fromStdString(result.gpuTopKSkipReason);
    }
    if (result.gpuRequested && !result.ok && m_lastMultiGpuSkipReason.isEmpty())
        m_lastMultiGpuSkipReason = QString::fromStdString(result.error);
    m_activeSearchUsesGpu = result.gpuUsed || result.gpuScoreUsed || result.gpuTopKUsed;

    if (!result.ok) {
        m_multiPlans.clear();
        m_multiResultState = QStringLiteral("failed");
        m_multiResultElapsedMs = result.elapsedMs;
        QString msg = QString::fromStdString(result.error);
        // v3.15.5：核心兜底拒绝（Java <1.18）在 GUI 侧给出本地化提示，而不是裸英文诊断。
        if (result.error.find("requires Java 1.18+") != std::string::npos) {
            msg = slime::ui::t("ui.multiFarm.onlyJava118")
                      .arg(QString::fromUtf8(
                          slime::BiomeMap::labelForVersionId(m_mapJavaVersionId)));
        }
        if (m_w->progressInfo) m_w->progressInfo->setText(slime::ui::t("ui.multiFarm.failed").arg(msg));
        if (m_w->resultView) {
            m_w->resultView->show();
            m_w->resultView->setPlainText(slime::ui::t("ui.multiFarm.failed").arg(msg));
            if (result.gpuRequested) {
                m_w->resultView->append(
                    slime::ui::t("ui.multiFarm.result.gpuStrictFailed").arg(msg));
            }
        }
        appendMultiFarmStreamLine(slime::ui::t("ui.multiFarm.streamFailed").arg(msg),
                                  result.elapsedMs, true);
        addFeedback(1, slime::ui::t("ui.multiFarm.failed").arg(msg));
        setStatus(slime::ui::t("ui.multiFarm.failedStatus"));
        updateStartEnabled();
        return;
    }

    m_multiPlans = result.best;
    if (m_multiPlans.empty()) {
        // 取消/预算到期时核心可能尚未产生任何方案：不是失败，必须保留真实的取消/到期语义。
        m_multiResultState = result.cancelled
                                 ? QStringLiteral("cancelled")
                                 : (!result.complete ? QStringLiteral("budget")
                                                     : QStringLiteral("complete"));
        m_multiResultElapsedMs = result.elapsedMs;
        const QString statusText =
            result.cancelled
                ? slime::ui::t("ui.multiFarm.result.noPlanCancelled")
                : (!result.complete ? slime::ui::t("ui.multiFarm.result.noPlanBudget")
                                    : slime::ui::t("ui.multiFarm.result.noPlan"));
        if (m_w->resultView) {
            m_w->resultView->show();
            m_w->resultView->setPlainText(statusText);
        }
        addFeedback(result.cancelled ? 0 : 1, statusText);
        setStatus(statusText);
        if (m_w->progressInfo) m_w->progressInfo->setText(statusText);
        updateStartEnabled();
        return;
    }
    m_multiResultState = result.cancelled
                             ? QStringLiteral("cancelled")
                             : (result.complete ? QStringLiteral("complete")
                                                : QStringLiteral("budget"));
    m_multiResultElapsedMs = result.elapsedMs;
    const MultiFarmPlan& plan = m_multiPlans.front();
    // v3.15.2（sim-upper）：收尾补算（若搜索太短没冻结）并更新最终「较上次最优」状态，
    // 之后左侧面板与右侧结果文本都读取同一份最终状态。
    finishMultiFarmSimulation(result, plan.scoreScaled);
    // v3.18.5：报告/覆盖层使用搜索开始时的快照（此前读取完成时表单，存在被改值后语义错位风险）。
    const int centerChunkX = m_multiResultCenterX / kMultiBlocksPerOverworldChunk;
    const int centerChunkZ = m_multiResultCenterZ / kMultiBlocksPerOverworldChunk;
    const int searchHalfChunks = m_multiResultSearchHalf / kMultiBlocksPerOverworldChunk;
    const int scatterHalfNether = m_multiResultScatterHalf / kMultiOverworldBlocksPerNetherBlock;
    const int centerX = m_multiResultCenterX;
    const int centerZ = m_multiResultCenterZ;
    const int searchHalfBlocks = m_multiResultSearchHalf;
    const int scatterHalfBlocks = m_multiResultScatterHalf;
    // v3.15.4（i18n）：结果正文全部来自语言包（此前硬编码中文，英文/繁体界面会混排）。
    QStringList lines;
    lines << slime::ui::t("ui.multiFarm.result.title");
    lines << slime::ui::t("ui.multiFarm.result.score").arg(plan.score, 0, 'f', 6);
    // v3.15.2（sim-upper）：模拟上界三行（q 为本次搜索快照；未生成时显示 —）。
    {
        const QString qText = QString::number(m_multiSim.q * 100.0, 'f', 2);
        const bool hasUpper = m_multiSim.has && m_multiSim.upperScore > 0.0;
        const double best = static_cast<double>(plan.scoreScaled) / 1e9;
        const QString upperText = hasUpper ? multiFarmSimNum(m_multiSim.upperScore) : multiFarmSimDash();
        const QString ratioText =
            hasUpper ? multiFarmSimNum(best / m_multiSim.upperScore * 100.0) : multiFarmSimDash();
        const QString improvementText =
            (m_multiSim.hasBest && !m_multiSim.improvement.isEmpty()) ? m_multiSim.improvement
                                                                      : multiFarmSimDash();
        lines << slime::ui::t("ui.multiFarm.sim.resultUpper")
                     .arg(qText)
                     .arg(upperText);
        lines << slime::ui::t("ui.multiFarm.sim.ratio").arg(ratioText);
        lines << slime::ui::t("ui.multiFarm.sim.previous").arg(improvementText);
        if (m_multiSim.warning)
            lines << slime::ui::t("ui.multiFarm.sim.warning");
        // 明确口径：这是统计模拟参考，不是严格数学上界，也不是已标定的真实概率。
        lines << slime::ui::t("ui.multiFarm.sim.model");
    }
    {
        // v3.15.5（AFK 最小玩家数覆盖）：完整覆盖 / 未覆盖目标格 / 禁刷违规 / 假人数。
        lines << multiFarmCoverageLines(plan);
    }
    lines << slime::ui::t("ui.multiFarm.result.ties").arg(m_multiPlans.size());
    lines << slime::ui::t("ui.multiFarm.result.searchCenter")
                 .arg(centerX)
                 .arg(centerZ)
                 .arg(searchHalfBlocks);
    // v3.15.5（AFK 最小玩家数覆盖，Java 1.18+ 锁定几何）：
    //   刷怪平台层（目标格所在层）Y0 = 世界最低层 -64 + 1 = -63；
    //   全部假人固定 Y = -38（平台上方 25 格，Δ=25 > 24 禁刷半径 ⇒ 平台层无禁刷区）。
    lines << slime::ui::t("ui.multiFarm.result.spawnY").arg(plan.coverage.platformY);
    lines << slime::ui::t("ui.multiFarm.result.toolY").arg(plan.coverage.toolY);
    lines << slime::ui::t("ui.multiFarm.result.scatterRange")
                 .arg(scatterHalfNether)
                 .arg(scatterHalfBlocks);
    for (size_t planIdx = 0; planIdx < m_multiPlans.size(); ++planIdx) {
        const auto& mp = m_multiPlans[planIdx];
        if (m_multiPlans.size() > 1) {
            lines << QString();
            lines << slime::ui::t("ui.multiFarm.result.planHeader")
                         .arg(planIdx + 1)
                         .arg(m_multiPlans.size());
        }
        lines << slime::ui::t("ui.multiFarm.result.smallRect")
                     .arg(mp.smallMinX)
                     .arg(mp.smallMaxX)
                     .arg(mp.smallMinZ)
                     .arg(mp.smallMaxZ);
        lines << slime::ui::t("ui.multiFarm.result.portalCount").arg(mp.portals.size());
        lines << slime::ui::t("ui.multiFarm.result.portalsHeader");
        for (size_t i = 0; i < mp.portals.size(); ++i) {
            const auto& p = mp.portals[i];
            lines << slime::ui::t("ui.multiFarm.result.portalLine")
                         .arg(i + 1)
                         .arg(p.netherX)
                         .arg(p.netherZ)
                         .arg(p.overX)
                         .arg(p.overZ);
        }
        lines << slime::ui::t("ui.multiFarm.result.toolsHeader").arg(mp.tools.size());
        for (size_t i = 0; i < mp.tools.size(); ++i) {
            const auto& t = mp.tools[i];
            lines << slime::ui::t("ui.multiFarm.result.toolLine")
                         .arg(i + 1)
                         .arg(t.x)
                         .arg(t.y)
                         .arg(t.z);
        }
    }
    lines << slime::ui::t("ui.multiFarm.result.note");
    // v3.15.x：结果文本标注算法档位；快速全图档明确质量不保证。
    const slime::MultiFarmSearchMode finishedMode =
        m_w->multiMode
            ? static_cast<slime::MultiFarmSearchMode>(m_w->multiMode->currentData().toInt())
            : slime::MultiFarmSearchMode::Exhaustive;
    const bool fastTier = finishedMode == slime::MultiFarmSearchMode::FastFullMap;
    // v3.15.3：把本次 GPU 使用诊断镜像到成员（GUI 自检/无界面探针/日志统一读取）。
    m_lastMultiGpuRequested = result.gpuRequested;
    m_activeSearchUsesGpu = result.gpuUsed || result.gpuScoreUsed || result.gpuTopKUsed;
    m_lastMultiGpuUsed = result.gpuUsed;
    m_lastMultiGpuScoreUsed = result.gpuScoreUsed;
    m_lastMultiGpuTopKUsed = result.gpuTopKUsed;
    m_lastMultiGpuTopKPositions = result.gpuTopKPositions;
    m_lastMultiGpuTopKPoolEntries = result.gpuTopKPoolEntries;
    m_lastMultiGpuTierFast = fastTier;
    m_lastMultiGpuBitmapCells = result.gpuBitmapCells;
    m_lastMultiGpuScoreCandidates = result.gpuScoreCandidates;
    m_lastMultiGpuSkipReason.clear();
    if (!result.gpuBitmapSkipReason.empty())
        m_lastMultiGpuSkipReason = QString::fromStdString(result.gpuBitmapSkipReason);
    if (!result.gpuScoreSkipReason.empty()) {
        if (!m_lastMultiGpuSkipReason.isEmpty()) m_lastMultiGpuSkipReason += QStringLiteral("; ");
        m_lastMultiGpuSkipReason += QString::fromStdString(result.gpuScoreSkipReason);
    }
    if (!result.gpuTopKSkipReason.empty()) {
        if (!m_lastMultiGpuSkipReason.isEmpty()) m_lastMultiGpuSkipReason += QStringLiteral("; ");
        m_lastMultiGpuSkipReason += QString::fromStdString(result.gpuTopKSkipReason);
    }
    if (fastTier) {
        lines << slime::ui::t("ui.multiFarm.result.fastTier");
    }
    // v3.15.4（GPU 开关审计）：结果文本必须如实反映「主开关」状态，不能静默省略 GPU 行。
    //   * 未启用 ⇒ 明确写「未启用，本次使用 CPU」；
    //   * 已启用：按核心返回的 gpuUsed/gpuScoreUsed + 跳过原因如实说明（快速档也有 GPU 路径）；
    //   * 已启用但不可用/未完成检测 ⇒ 明确写使用 CPU。
    const bool multiGpuEnabledNow = gpuAccelerationEnabled();
    if (!multiGpuEnabledNow) {
        lines << slime::ui::t("ui.multiFarm.result.gpuDisabledCpu");
    } else if (fastTier) {
        if (result.gpuScoreUsed) {
            lines << slime::ui::t("ui.multiFarm.result.gpuFastScore");
        } else if (result.gpuUsed) {
            lines << slime::ui::t("ui.multiFarm.result.gpuFastBitmap");
            if (!result.gpuScoreSkipReason.empty())
                lines << slime::ui::t("ui.multiFarm.result.gpuScoreSkip")
                             .arg(QString::fromStdString(result.gpuScoreSkipReason));
        } else if (result.gpuRequested) {
            lines << slime::ui::t("ui.multiFarm.result.gpuFastCpu");
            if (!result.gpuBitmapSkipReason.empty())
                lines << slime::ui::t("ui.multiFarm.result.gpuReason")
                             .arg(QString::fromStdString(result.gpuBitmapSkipReason));
            if (!result.gpuScoreSkipReason.empty())
                lines << slime::ui::t("ui.multiFarm.result.gpuScoreSkip")
                             .arg(QString::fromStdString(result.gpuScoreSkipReason));
        } else {
            lines << slime::ui::t("ui.multiFarm.result.gpuUnavailableCpu");
        }
    } else if (result.gpuUsed) {
        lines << (result.gpuScoreUsed ? slime::ui::t("ui.multiFarm.result.gpuBitmapScore")
                                      : slime::ui::t("ui.multiFarm.result.gpuBitmapOnly"));
        if (!result.gpuScoreUsed && !result.gpuScoreSkipReason.empty())
            lines << slime::ui::t("ui.multiFarm.result.gpuScoreSkip")
                         .arg(QString::fromStdString(result.gpuScoreSkipReason));
    } else if (result.gpuRequested) {
        // GPU 已传入但预取失败/超限：明确告知改用 CPU，并给出核心侧原因（不再静默）。
        lines << slime::ui::t("ui.multiFarm.result.gpuRequestedCpu");
        if (!result.gpuBitmapSkipReason.empty())
            lines << slime::ui::t("ui.multiFarm.result.gpuReason")
                         .arg(QString::fromStdString(result.gpuBitmapSkipReason));
    } else {
        lines << slime::ui::t("ui.multiFarm.result.gpuUnavailableCpu");
    }
    if (result.gpuWeightUsed) {
        lines << slime::ui::t("ui.multiFarm.result.gpuWeights")
                     .arg(static_cast<qlonglong>(result.gpuWeightCells));
    }
    if (result.gpuLocalSearchUsed) {
        lines << slime::ui::t("ui.multiFarm.result.gpuLocalSearch")
                     .arg(static_cast<qlonglong>(result.gpuLocalSearchPositions));
    }
    if (result.gpuFastEvalUsed) {
        lines << slime::ui::t("ui.multiFarm.result.gpuFastEval")
                     .arg(static_cast<qlonglong>(result.gpuFastEvalPositions));
    }
    // v3.18.5：精确档候选池 top-K 的 GPU 使用情况（不掩盖仍由 CPU 做的部分）。
    if (!fastTier) {
        if (result.gpuTopKUsed) {
            if (!result.gpuTopKSkipReason.empty() &&
                result.gpuTopKPositions < result.gpuTopKTotalPositions) {
                lines << slime::ui::t("ui.multiFarm.result.gpuTopKPartial")
                             .arg(static_cast<qlonglong>(result.gpuTopKPositions))
                             .arg(static_cast<qlonglong>(result.gpuTopKTotalPositions));
            } else {
                lines << slime::ui::t("ui.multiFarm.result.gpuTopK")
                             .arg(static_cast<qlonglong>(result.gpuTopKPositions))
                             .arg(static_cast<qlonglong>(result.gpuTopKPoolEntries));
            }
        } else if (result.gpuRequested && !result.gpuTopKSkipReason.empty()) {
            lines << slime::ui::t("ui.multiFarm.result.gpuTopKSkip")
                         .arg(QString::fromStdString(result.gpuTopKSkipReason));
        }
    }
    if (result.gpuRequested) {
        Logger::info(std::string("多人农场 GPU 诊断：tier=") + (fastTier ? "fast" : "exhaustive") +
                     " used=" + (result.gpuUsed ? "1" : "0") +
                     " score=" + (result.gpuScoreUsed ? "1" : "0") +
                     " topK=" + (result.gpuTopKUsed ? "1" : "0") +
                     " topKPositions=" + std::to_string(result.gpuTopKPositions) +
                     " topKPoolEntries=" + std::to_string(result.gpuTopKPoolEntries) +
                     " topKUs=" + std::to_string(result.gpuTopKUs) +
                     " bitmapCells=" + std::to_string(result.gpuBitmapCells) +
                     " scoreCandidates=" + std::to_string(result.gpuScoreCandidates) +
                     " reason=" +
                     (m_lastMultiGpuSkipReason.isEmpty() ? std::string("none")
                                                         : m_lastMultiGpuSkipReason.toStdString()));
    } else if (multiGpuEnabledNow) {
        Logger::info("多人农场 GPU 诊断：GPU 已启用但本次未注入 GpuScan（快速档/不可用/未完成检测）");
    }
    if (result.cancelled)
        lines << slime::ui::t("ui.multiFarm.result.status.cancelled");
    else if (!result.complete)
        lines << slime::ui::t("ui.multiFarm.result.status.budget");
    else
        lines << slime::ui::t("ui.multiFarm.result.status.complete");

    if (m_w->resultView) {
        m_w->resultView->show();
        m_w->resultView->setPlainText(lines.join(QLatin1Char('\n')));
    }
    if (m_w->resultTable) m_w->resultTable->hide();
    if (m_resultCountLabel) {
        m_resultCountLabel->setText(slime::ui::t("ui.multiFarm.countLabelDone")
                                        .arg(plan.score, 0, 'f', 3)
                                        .arg(m_multiPlans.size()));
    }

    applyMultiFarmPlanMapView(plan);
    if (m_w->progressInfo) {
        m_w->progressInfo->setText(slime::ui::t("ui.multiFarm.finished").arg(plan.score, 0, 'f', 6));
    }
    // v3.15.2（UI 需求 3）：结束节点写一行汇总（取消/预算到期/正常完成的措辞不同）。
    {
        const QString status = result.cancelled
                                   ? slime::ui::t("ui.multiFarm.status.cancelled")
                                   : (result.complete ? slime::ui::t("ui.multiFarm.status.complete")
                                                      : slime::ui::t("ui.multiFarm.status.budget"));
        appendMultiFarmStreamLine(slime::ui::t("ui.multiFarm.streamDone")
                                      .arg(plan.score, 0, 'f', 3)
                                      .arg(plan.portals.size())
                                      .arg(static_cast<double>(result.elapsedMs) / 1000.0, 0, 'f', 1)
                                      .arg(status),
                                  result.elapsedMs, true);
    }
    // v3.15.2（sim-upper）：结束节点补一行模拟上界汇总（最终比值 + 较上次最优）。
    // 搜索中已按新最优限速写过同类行；这里保证短搜索/无改进搜索也能在流水里留下最终口径。
    if (m_multiSim.has && m_multiSim.upperScore > 0.0) {
        const double finalBest = static_cast<double>(plan.scoreScaled) / 1e9;
        const double finalRatio = finalBest / m_multiSim.upperScore * 100.0;
        appendMultiFarmSimStreamLine(
            slime::ui::t("ui.multiFarm.sim.streamBest")
                .arg(multiFarmSimNum(finalRatio))
                .arg(m_multiSim.improvement),
            result.elapsedMs, true);
    }
    setStatus(result.cancelled ? slime::ui::t("ui.multiFarm.status.cancelledStatus")
                               : slime::ui::t("ui.multiFarm.status.completeStatus"));
    addFeedback(0, slime::ui::t("ui.multiFarm.feedbackDone")
                       .arg(plan.score, 0, 'f', 6)
                       .arg(plan.portals.size())
                       .arg(plan.tools.size())
                       .arg(result.cancelled ? slime::ui::t("ui.multiFarm.cancelSuffix")
                                             : QString()));
    updateStartEnabled();
}

// v3.18.5：把指定并列方案显示到地图（窗口/传送门/假人 overlay 与视野）。
// 结果卡点击「在地图查看」时调用；只切换地图显示，不改变结果/不重新搜索。
void MainWindow::applyMultiFarmPlanMapView(const MultiFarmPlan& plan)
{
    if (!m_map) return;
    const int centerX = m_multiResultCenterX;
    const int centerZ = m_multiResultCenterZ;
    const int searchHalf = m_multiResultSearchHalf;
    applyMultiFarmOverlay(m_map, plan, centerX, centerZ, searchHalf);
    m_map->setResults({});
    m_map->setAfkCandidates({});
    if (!plan.windows.empty()) {
        QRect unionRect = QRect(plan.windows.front().minX, plan.windows.front().minZ,
                                plan.windows.front().maxX - plan.windows.front().minX + 1,
                                plan.windows.front().maxZ - plan.windows.front().minZ + 1);
        for (const auto& w : plan.windows) {
            unionRect = unionRect.united(QRect(w.minX, w.minZ, w.maxX - w.minX + 1,
                                               w.maxZ - w.minZ + 1));
        }
        const int vw = (std::max)(200, m_map->width());
        const int vh = (std::max)(200, m_map->height());
        const double sx = static_cast<double>(vw) / (std::max)(1, unionRect.width()) * 0.82;
        const double sz = static_cast<double>(vh) / (std::max)(1, unionRect.height()) * 0.82;
        m_map->setView(unionRect.center().x() + 0.5, unionRect.center().y() + 0.5,
                       (std::max)(0.02, (std::min)(sx, sz)));
    } else {
        m_map->setView(centerX, centerZ,
                       (std::max)(0.02, static_cast<double>(m_map->width()) /
                                            (2.0 * (searchHalf + 128.0))));
    }
    m_map->refreshNow();
}

void MainWindow::focusMultiPlan(int index)
{
    if (m_multiFarmSearching || !m_map) return;
    if (index < 0 || index >= static_cast<int>(m_multiPlans.size())) return;
    applyMultiFarmPlanMapView(m_multiPlans[static_cast<size_t>(index)]);
}

void MainWindow::stopMultiFarmForShutdown()
{
    m_multiFarmCancel.store(true, std::memory_order_relaxed);
    if (m_multiThread.joinable()) m_multiThread.join();
    m_multiFarmSearching = false;
}
