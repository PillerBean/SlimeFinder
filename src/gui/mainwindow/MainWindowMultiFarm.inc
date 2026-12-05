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

// v3.15.2（AFK 口径同步）：Java 史莱姆区块刷怪层 y<40，默认挂机/刷怪平台层取 Y=39
// （1.18+ 与旧版 Java 均适用；允许空中平台）。多人农场的工具人输出 Y 与群系权重采样
// 统一用这一层，不再写死 -63。核心后续若改为自动选择 Y，GUI 仍以 core 返回的 tools 为准。
constexpr int kMultiFarmSpawnY = 39;

int multiFarmSpawnY()
{
    return kMultiFarmSpawnY;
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

// v3.15.2（AFK 口径，可选依赖）：核心合并「工具人 24 格禁刷球全局并集扣除」后会新增
// effectiveScore / suppressedScoreScaled / unactivatedScoreScaled / coverageExact 字段。
// 这里用 C++20 requires 表达式做可选依赖：当前核心字段不存在 → 输出空串（不显示）；
// 核心合并后重新编译即自动显示，GUI 不会因字段缺失而编译失败。
template <typename Plan>
QString multiFarmEffectiveCoverageLine(const Plan& plan)
{
    if constexpr (requires {
                      plan.effectiveScore;
                      plan.suppressedScoreScaled;
                      plan.unactivatedScoreScaled;
                      plan.coverageExact;
                  }) {
        return QStringLiteral("有效覆盖（扣除所有工具人 24 格禁刷球）：%1（覆盖统计精确：%2）")
            .arg(plan.effectiveScore, 0, 'f', 6)
            .arg(plan.coverageExact ? QStringLiteral("是") : QStringLiteral("否"));
    } else {
        (void)plan;
        return QString();
    }
}

QString multiFarmInterimText(const MultiFarmPlan& plan, int centerX, int centerZ, int searchHalf,
                             int64_t elapsedMs)
{
    QStringList lines;
    lines << QStringLiteral("多人农场结果（搜索中，实时更新）");
    lines << QStringLiteral("已用时：%1 秒").arg(static_cast<double>(elapsedMs) / 1000.0, 0, 'f', 1);
    lines << QStringLiteral("得分（1×1 加权面积）：%1").arg(plan.score, 0, 'f', 6);
    {
        const QString effective = multiFarmEffectiveCoverageLine(plan);
        if (!effective.isEmpty()) lines << effective;
    }
    lines << QStringLiteral("搜索中心（主世界方块）：(%1, %2)，大方形搜索范围半边 %3 方块")
                 .arg(centerX).arg(centerZ).arg(searchHalf);
    lines << QStringLiteral("小方形收集范围（主世界方块）：X[%1..%2] Z[%3..%4]")
                 .arg(plan.smallMinX).arg(plan.smallMaxX).arg(plan.smallMinZ).arg(plan.smallMaxZ);
    lines << QStringLiteral("收集所用地狱门数 K：%1").arg(plan.portals.size());
    lines << QStringLiteral("收集传送门（地狱格 X/Z）→ 主世界窗口中心（方块）：");
    for (size_t i = 0; i < plan.portals.size(); ++i) {
        const auto& p = plan.portals[i];
        lines << QStringLiteral("  #%1  地狱 (%2, %3) 格  →  主世界 (%4, %5) 方块")
                     .arg(i + 1).arg(p.netherX).arg(p.netherZ).arg(p.overX).arg(p.overZ);
    }
    lines << QStringLiteral("挂机点（主世界 X/Y/Z，方块）：%1 个").arg(plan.tools.size());
    for (size_t i = 0; i < plan.tools.size() && i < 20; ++i) {
        const auto& t = plan.tools[i];
        lines << QStringLiteral("  #%1  (%2, %3, %4)").arg(i + 1).arg(t.x).arg(t.y).arg(t.z);
    }
    lines << QStringLiteral("说明：搜索仍在进行，最后完成时会用最终最优结果覆盖本列表。");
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
        setStatus(QStringLiteral("多人农场已在运行"));
        return;
    }
    if (!m_w || !m_w->javaRadio || !m_w->javaRadio->isChecked()) {
        addFeedback(1, slime::ui::t("ui.multiFarm.onlyJava"));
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
    // v3.15.2（AFK 口径）：工具人/刷怪平台层 = Y 39（Java 史莱姆刷怪层 y<40），
    // 群系权重采样也用同一层，保证权重与实际刷怪层一致。
    const int spawnY = multiFarmSpawnY();
    const int toolY = spawnY;

    if (m_w->gpuCheck && m_w->gpuCheck->isChecked()) ensureGpuScanOnce();
    slime::GpuScan* gpu = m_gpuAvailable ? m_gpuScan.get() : nullptr;

    m_multiFarmCancel.store(false, std::memory_order_relaxed);
    m_multiFarmSearching = true;
    m_multiStreamLastMs = 0;
    clearResultsForNewSearch();
    setRunningUi(true);
    setInputsEnabled(false);
    m_w->cancel->setEnabled(true);
    m_w->progress->setRange(0, 1000);
    m_w->progress->setValue(0);
    m_w->progressInfo->setText(slime::ui::t("ui.multiFarm.preparing"));
    if (m_w->resultTable) m_w->resultTable->hide();
    if (m_w->resultView) {
        m_w->resultView->show();
        m_w->resultView->setPlainText(QStringLiteral("多人农场搜索中…\n取消或时间预算到期时会返回当前已知最优结果。"));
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
    m_multiThread = std::thread([this, seed, centerX, centerZ, searchHalf, scatterHalf, portalCount,
                                 budgetMs, workerThreads, searchMode, spawnY, toolY, mapVersionId,
                                 gpu]() {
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
        opt.toolY = toolY;
        opt.gpu = gpu;
        opt.cancel = &m_multiFarmCancel;
        auto biome = std::make_shared<slime::BiomeMap>();
        if (!biome->init(mapVersionId, seed)) {
            slime::MultiFarmResult bad;
            bad.ok = false;
            bad.error = "群系地图初始化失败";
            QMetaObject::invokeMethod(this, [this, bad]() { onMultiFarmFinished(bad); },
                                      Qt::QueuedConnection);
            return;
        }
        opt.isSlimeChunk = [seed](int cx, int cz) {
            return slime::SlimeEngine::isSlimeChunkJava(seed, cx, cz);
        };
        // v3.15.2（AFK 口径）：权重采样层与工具人刷怪层一致 = Y 39。
        opt.chunkWeight = [biome, spawnY](int cx, int cz) -> double {
            const int bx = cx * 16 + 8;
            const int bz = cz * 16 + 8;
            const int biomeId = biome->biomeAtY(bx, spawnY, bz, 1);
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
            }, Qt::QueuedConnection);
        };
        opt.onBest = [this, centerX, centerZ, searchHalf](const slime::MultiFarmPlan& plan,
                                                         int64_t elapsedMs) {
            QMetaObject::invokeMethod(this, [this, plan, elapsedMs, centerX, centerZ, searchHalf]() {
                if (!m_multiFarmSearching) return;
                m_multiPlans.clear();
                m_multiPlans.push_back(plan);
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
            result.error = "多人农场核心异常";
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

    if (!result.ok) {
        const QString msg = QString::fromStdString(result.error);
        if (m_w->progressInfo) m_w->progressInfo->setText(slime::ui::t("ui.multiFarm.failed").arg(msg));
        if (m_w->resultView) {
            m_w->resultView->show();
            m_w->resultView->setPlainText(slime::ui::t("ui.multiFarm.failed").arg(msg));
        }
        appendMultiFarmStreamLine(slime::ui::t("ui.multiFarm.streamFailed").arg(msg),
                                  result.elapsedMs, true);
        addFeedback(1, slime::ui::t("ui.multiFarm.failed").arg(msg));
        setStatus(QStringLiteral("多人农场失败"));
        updateStartEnabled();
        return;
    }

    m_multiPlans = result.best;
    const MultiFarmPlan& plan = m_multiPlans.front();
    // v3.15.2：完成时按控件当前（新单位）值换算内部方块，供报告/覆盖层使用。
    const int centerChunkX = m_w->multiCenterX ? m_w->multiCenterX->value() : 0;
    const int centerChunkZ = m_w->multiCenterZ ? m_w->multiCenterZ->value() : 0;
    const int searchHalfChunks = m_w->multiSearchHalf ? m_w->multiSearchHalf->value() : 0;
    const int scatterHalfNether = m_w->multiScatterHalf ? m_w->multiScatterHalf->value() : 0;
    const int centerX = multiFarmCenterXBlocks(centerChunkX);
    const int centerZ = multiFarmCenterZBlocks(centerChunkZ);
    const int searchHalfBlocks = multiFarmSearchHalfBlocks(searchHalfChunks);
    const int scatterHalfBlocks = multiFarmScatterHalfBlocks(scatterHalfNether);
    // v3.15.2：结果仍输出地狱传送门 X/Z 与映射后的主世界窗口中心，但标注清楚单位。
    QStringList lines;
    lines << QStringLiteral("多人农场结果");
    lines << QStringLiteral("得分（1×1 加权面积）：%1").arg(plan.score, 0, 'f', 6);
    {
        // v3.15.2（AFK 口径，可选依赖）：核心合并后自动显示「有效覆盖（扣除 24 格禁刷球）」。
        const QString effective = multiFarmEffectiveCoverageLine(plan);
        if (!effective.isEmpty()) lines << effective;
    }
    lines << QStringLiteral("同分最优方案：%1 个（最多显示 20 个）").arg(m_multiPlans.size());
    lines << QStringLiteral("搜索中心（主世界方块）：(%1, %2)，大方形搜索范围半边 %3 方块")
                 .arg(centerX)
                 .arg(centerZ)
                 .arg(searchHalfBlocks);
    const int shownToolY = plan.toolY > 0 ? plan.toolY : kMultiFarmSpawnY;
    const int shownSpawnY = plan.spawnPlaneY > 0 ? plan.spawnPlaneY : shownToolY;
    lines << QStringLiteral("工具人刷怪/挂机层：Y=%1（Java 史莱姆刷怪层 y<40；允许空中平台）")
                 .arg(shownToolY);
    if (shownSpawnY != shownToolY)
        lines << QStringLiteral("有效覆盖评估刷怪平台层：Y=%1").arg(shownSpawnY);
    lines << QStringLiteral("收集范围（小方形半边）：%1 地狱格（= %2 主世界方块）")
                 .arg(scatterHalfNether)
                 .arg(scatterHalfBlocks);
    for (size_t planIdx = 0; planIdx < m_multiPlans.size(); ++planIdx) {
        const auto& mp = m_multiPlans[planIdx];
        if (m_multiPlans.size() > 1) {
            lines << QString();
            lines << QStringLiteral("===== 同分方案 #%1 / %2 =====").arg(planIdx + 1).arg(m_multiPlans.size());
        }
        lines << QStringLiteral("小方形收集范围（主世界方块）：X[%1..%2] Z[%3..%4]")
                     .arg(mp.smallMinX)
                     .arg(mp.smallMaxX)
                     .arg(mp.smallMinZ)
                     .arg(mp.smallMaxZ);
        lines << QStringLiteral("收集所用地狱门数 K：%1").arg(mp.portals.size());
        lines << QStringLiteral("收集传送门（地狱格 X/Z）→ 主世界窗口中心（方块）：");
        for (size_t i = 0; i < mp.portals.size(); ++i) {
            const auto& p = mp.portals[i];
            lines << QStringLiteral("  #%1  地狱 (%2, %3) 格  →  主世界 (%4, %5) 方块")
                         .arg(i + 1)
                         .arg(p.netherX)
                         .arg(p.netherZ)
                         .arg(p.overX)
                         .arg(p.overZ);
        }
        lines << QStringLiteral("挂机点（主世界 X/Y/Z，方块）：%1 个").arg(mp.tools.size());
        for (size_t i = 0; i < mp.tools.size(); ++i) {
            const auto& t = mp.tools[i];
            lines << QStringLiteral("  #%1  (%2, %3, %4)").arg(i + 1).arg(t.x).arg(t.y).arg(t.z);
        }
    }
    lines << QStringLiteral("说明：窗口按 256×256、Nether 整数点×8 映射；工具人覆盖为近似最优。");
    {
        // v3.15.x：结果文本标注算法档位；快速全图档明确质量不保证。
        const slime::MultiFarmSearchMode finishedMode =
            m_w->multiMode
                ? static_cast<slime::MultiFarmSearchMode>(m_w->multiMode->currentData().toInt())
                : slime::MultiFarmSearchMode::Exhaustive;
        if (finishedMode == slime::MultiFarmSearchMode::FastFullMap)
            lines << QStringLiteral("档位：快速全图（粗步长海螺 + 高分区域细化采样）—— "
                                    "可在超大/全图范围完成，但结果质量不保证。");
    }
    if (result.cancelled)
        lines << QStringLiteral("状态：已取消，以上为取消时的已知最优结果。");
    else if (!result.complete)
        lines << QStringLiteral("状态：时间预算到期，以上为当前已知最优结果。");
    else
        lines << QStringLiteral("状态：搜索完成。");
    if (result.gpuUsed)
        lines << (result.gpuScoreUsed ? QStringLiteral("GPU：已用于史莱姆位图预取与窗口加权评分。")
                                      : QStringLiteral("GPU：已用于史莱姆位图预取。"));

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

    if (m_map) {
        applyMultiFarmOverlay(m_map, plan, centerX, centerZ, searchHalfBlocks);
        m_map->setResults({});
        m_map->setAfkCandidates({});
        const int searchHalf = searchHalfBlocks;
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

void MainWindow::stopMultiFarmForShutdown()
{
    m_multiFarmCancel.store(true, std::memory_order_relaxed);
    if (m_multiThread.joinable()) m_multiThread.join();
    m_multiFarmSearching = false;
}
