// v3.15.0：多人农场（极限模式）GUI 接入。
// 核心 planMultiFarm 在后台线程运行；取消/超时由核心保证返回当前已知最优。

#include "core/BiomeMap.h"
#include "core/MultiFarmPlanner.h"
#include "core/SpawnWeights.h"

#include <QDateTime>

#include <algorithm>
#include <exception>
#include <QMetaObject>
#include <QPointer>
#include <QStringList>

#include <memory>

namespace {
int multiFarmLowestY(int mapVersionId)
{
    // 与环形搜索的固定刷怪层保持一致：1.18+ 为 -63，旧版本为 1。
    return mapVersionId >= 5 ? -63 : 1;
}
QString multiFarmInterimText(const MultiFarmPlan& plan, int centerX, int centerZ, int searchHalf,
                              int64_t elapsedMs)
{
    QStringList lines;
    lines << QStringLiteral("多人农场结果（搜索中，实时更新）");
    lines << QStringLiteral("已用时：%1 秒").arg(static_cast<double>(elapsedMs) / 1000.0, 0, 'f', 1);
    lines << QStringLiteral("得分（1×1 加权面积）：%1").arg(plan.score, 0, 'f', 6);
    lines << QStringLiteral("大方形：中心 (%1,%2)，半边 %3 区块")
                 .arg(centerX).arg(centerZ).arg(searchHalf);
    lines << QStringLiteral("小方形：X[%1..%2] Z[%3..%4]")
                 .arg(plan.smallMinX).arg(plan.smallMaxX).arg(plan.smallMinZ).arg(plan.smallMaxZ);
    lines << QStringLiteral("收集传送门（地狱 X/Z）：");
    for (size_t i = 0; i < plan.portals.size(); ++i) {
        const auto& p = plan.portals[i];
        lines << QStringLiteral("  #%1  地狱 (%2, %3)  →  主世界中心 (%4, %5)")
                     .arg(i + 1).arg(p.netherX).arg(p.netherZ).arg(p.overX).arg(p.overZ);
    }
    lines << QStringLiteral("挂机点（主世界 X/Y/Z）：%1 个").arg(plan.tools.size());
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
    for (const auto& w : plan.windows)
        overlay.windows.emplace_back(w.minX, w.minZ, w.maxX - w.minX + 1, w.maxZ - w.minZ + 1);
    for (const auto& p : plan.portals) overlay.portalCenters.emplace_back(p.overX, p.overZ);
    for (const auto& t : plan.tools) overlay.tools.emplace_back(t.x, t.z);
    map->setMultiFarmOverlay(overlay);
}

} // namespace

void MainWindow::updateMultiFarmEstimate()
{
    if (!m_w || !m_w->multiEstimate || !m_w->multiSearchHalf || !m_w->multiScatterHalf ||
        !m_w->multiPortalCount) {
        return;
    }
    const int searchHalf = m_w->multiSearchHalf->value();
    const int scatterHalf = m_w->multiScatterHalf->value();
    const int portalCount = m_w->multiPortalCount->value();
    // v3.15.x：预计耗时标签要反映当前选择的算法档位。
    const slime::MultiFarmSearchMode mode =
        m_w->multiMode
            ? static_cast<slime::MultiFarmSearchMode>(m_w->multiMode->currentData().toInt())
            : slime::MultiFarmSearchMode::Exhaustive;
    const slime::MultiFarmEstimate est =
        slime::estimateMultiFarmTime(searchHalf, scatterHalf, portalCount, mode);
    if (!est.ok) {
        m_w->multiEstimate->setText(slime::ui::t("ui.multiFarm.badHalves"));
        return;
    }
    QString text = slime::ui::t("ui.multiFarm.estimate")
                       .arg(est.seconds, 0, 'f', 1)
                       .arg(est.smallSquareCount)
                       .arg(est.lowSeconds, 0, 'f', 1)
                       .arg(est.highSeconds, 0, 'f', 1);
    if (mode == slime::MultiFarmSearchMode::FastFullMap) {
        text += QStringLiteral("（快速全图档：约 %1 个采样位置，粗→细采样，质量不保证）")
                    .arg(est.smallSquareCount);
    }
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
        !m_w->multiScatterHalf || !m_w->multiPortalCount) {
        return;
    }
    int64_t seed = 0;
    if (!m_w->seedEdit ||
        !parseSeedForVersion(m_w->seedEdit->text(), slime::Version::Java, &seed)) {
        addFeedback(1, slime::ui::t("ui.multiFarm.seedRequired"));
        return;
    }
    const int centerX = m_w->multiCenterX->value();
    const int centerZ = m_w->multiCenterZ->value();
    const int searchHalf = m_w->multiSearchHalf->value();
    const int scatterHalf = m_w->multiScatterHalf->value();
    const int portalCount = m_w->multiPortalCount->value();
    if (scatterHalf <= 0 || scatterHalf > searchHalf) {
        addFeedback(1, slime::ui::t("ui.multiFarm.badHalves"));
        return;
    }
    const int lattice = (2 * scatterHalf) / 8 + 1;
    if (portalCount <= 0 || portalCount > lattice * lattice) {
        addFeedback(1, slime::ui::t("ui.multiFarm.tooManyPoints"));
        return;
    }
    const int64_t budgetMs = (m_w->multiInfiniteTime && m_w->multiInfiniteTime->isChecked())
                                 ? 0LL
                                 : static_cast<int64_t>(m_w->multiTimeMinutes->value()) * 60'000LL;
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
    const int lowestY = multiFarmLowestY(mapVersionId);
    const int toolY = lowestY;

    if (m_w->gpuCheck && m_w->gpuCheck->isChecked()) ensureGpuScanOnce();
    slime::GpuScan* gpu = m_gpuAvailable ? m_gpuScan.get() : nullptr;

    m_multiFarmCancel.store(false, std::memory_order_relaxed);
    m_multiFarmSearching = true;
    clearResultsForNewSearch();
    setRunningUi(true);
    setInputsEnabled(false);
    m_w->cancel->setEnabled(true);
    m_w->progress->setRange(0, 1000);
    m_w->progress->setValue(0);
    m_w->progressInfo->setText(QStringLiteral("多人农场：准备搜索…"));
    if (m_w->resultTable) m_w->resultTable->hide();
    if (m_w->resultView) {
        m_w->resultView->show();
        m_w->resultView->setPlainText(QStringLiteral("多人农场搜索中…\n取消或时间预算到期时会返回当前已知最优结果。"));
    }
    addFeedback(0, QStringLiteral("多人农场开始：K=%1，大方形半边长=%2，小方形半边长=%3，时间预算=%4，档位=%5")
                       .arg(portalCount)
                       .arg(searchHalf)
                       .arg(scatterHalf)
                       .arg(budgetMs == 0 ? QStringLiteral("无限") : QStringLiteral("%1 分钟").arg(budgetMs / 60000))
                       .arg(fastMode ? QStringLiteral("快速全图（质量不保证）") : QStringLiteral("全量精确")));

    if (m_multiThread.joinable()) {
        m_multiFarmCancel.store(true);
        m_multiThread.join();
    }
    m_multiThread = std::thread([this, seed, centerX, centerZ, searchHalf, scatterHalf, portalCount,
                                 budgetMs, workerThreads, searchMode, lowestY, toolY, mapVersionId,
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
        opt.chunkWeight = [biome, lowestY](int cx, int cz) -> double {
            const int bx = cx * 16 + 8;
            const int bz = cz * 16 + 8;
            const int biomeId = biome->biomeAtY(bx, lowestY, bz, 1);
            if (biomeId < 0) return 0.0;
            return slime::spawnWeight(biomeId, slime::Platform::Java);
        };
        opt.progress = [this](const slime::MultiFarmProgress& mp) {
            const int v = static_cast<int>(std::clamp(mp.fraction, 0.0, 1.0) * 1000.0);
            QMetaObject::invokeMethod(this, [this, v, mp]() {
                if (!m_multiFarmSearching) return;
                if (m_w->progress) m_w->progress->setValue(v);
                if (m_w->progressInfo) {
                    m_w->progressInfo->setText(
                        QStringLiteral("多人农场：已用时 %1 秒，距离上一次结果更新已有 %2 秒")
                            .arg(static_cast<double>(mp.elapsedMs) / 1000.0, 0, 'f', 1)
                            .arg(static_cast<double>(mp.sinceBestMs) / 1000.0, 0, 'f', 1));
                }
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
                    m_resultCountLabel->setText(QStringLiteral("多人农场 · 搜索中 · 当前最优 %1")
                                                    .arg(plan.score, 0, 'f', 3));
                }
                applyMultiFarmOverlay(m_map, plan, centerX, centerZ, searchHalf);
                if (m_map) m_map->refreshNow();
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
        if (m_w->progressInfo) m_w->progressInfo->setText(QStringLiteral("多人农场失败：%1").arg(msg));
        if (m_w->resultView) {
            m_w->resultView->show();
            m_w->resultView->setPlainText(QStringLiteral("多人农场失败：%1").arg(msg));
        }
        addFeedback(1, QStringLiteral("多人农场失败：%1").arg(msg));
        setStatus(QStringLiteral("多人农场失败"));
        updateStartEnabled();
        return;
    }

    m_multiPlans = result.best;
    const MultiFarmPlan& plan = m_multiPlans.front();
    QStringList lines;
    lines << QStringLiteral("多人农场结果");
    lines << QStringLiteral("得分（1×1 加权面积）：%1").arg(plan.score, 0, 'f', 6);
    lines << QStringLiteral("同分最优方案：%1 个（最多显示 20 个）").arg(m_multiPlans.size());
    lines << QStringLiteral("大方形：中心 (%1,%2)，半边长 %3")
                 .arg(m_w->multiCenterX->value())
                 .arg(m_w->multiCenterZ->value())
                 .arg(m_w->multiSearchHalf->value());
    for (size_t planIdx = 0; planIdx < m_multiPlans.size(); ++planIdx) {
        const auto& mp = m_multiPlans[planIdx];
        if (m_multiPlans.size() > 1) {
            lines << QString();
            lines << QStringLiteral("===== 同分方案 #%1 / %2 =====").arg(planIdx + 1).arg(m_multiPlans.size());
        }
        lines << QStringLiteral("小方形：X[%1..%2] Z[%3..%4]")
                     .arg(mp.smallMinX)
                     .arg(mp.smallMaxX)
                     .arg(mp.smallMinZ)
                     .arg(mp.smallMaxZ);
        lines << QStringLiteral("收集传送门（地狱 X/Z）：");
        for (size_t i = 0; i < mp.portals.size(); ++i) {
            const auto& p = mp.portals[i];
            lines << QStringLiteral("  #%1  地狱 (%2, %3)  →  主世界中心 (%4, %5)")
                         .arg(i + 1)
                         .arg(p.netherX)
                         .arg(p.netherZ)
                         .arg(p.overX)
                         .arg(p.overZ);
        }
        lines << QStringLiteral("挂机点（主世界 X/Y/Z）：%1 个").arg(mp.tools.size());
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
        m_resultCountLabel->setText(QStringLiteral("多人农场 · 最优 %1 · 同分 %2")
                                        .arg(plan.score, 0, 'f', 3)
                                        .arg(m_multiPlans.size()));
    }

    if (m_map) {
        MapPreviewWidget::MultiFarmOverlay overlay;
        overlay.active = true;
        overlay.bigRect = QRect(m_w->multiCenterX->value() - m_w->multiSearchHalf->value(),
                                m_w->multiCenterZ->value() - m_w->multiSearchHalf->value(),
                                2 * m_w->multiSearchHalf->value(),
                                2 * m_w->multiSearchHalf->value());
        overlay.smallRect = QRect(plan.smallMinX, plan.smallMinZ,
                                  plan.smallMaxX - plan.smallMinX,
                                  plan.smallMaxZ - plan.smallMinZ);
        for (const auto& w : plan.windows)
            overlay.windows.emplace_back(w.minX, w.minZ, w.maxX - w.minX + 1, w.maxZ - w.minZ + 1);
        for (const auto& p : plan.portals) overlay.portalCenters.emplace_back(p.overX, p.overZ);
        for (const auto& t : plan.tools) overlay.tools.emplace_back(t.x, t.z);
        m_map->setMultiFarmOverlay(overlay);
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
            m_map->setView(m_w->multiCenterX->value(), m_w->multiCenterZ->value(),
                           (std::max)(0.02, static_cast<double>(m_map->width()) /
                                                (2.0 * (m_w->multiSearchHalf->value() + 128.0))));
        }
        m_map->refreshNow();
    }
    if (m_w->progressInfo)
        m_w->progressInfo->setText(QStringLiteral("多人农场：已知最优 %1").arg(plan.score, 0, 'f', 6));
    setStatus(result.cancelled ? QStringLiteral("多人农场已取消（已返回已知最优）")
                               : QStringLiteral("多人农场完成"));
    addFeedback(0, QStringLiteral("多人农场完成：得分 %1，传送门 %2，挂机点 %3%4")
                       .arg(plan.score, 0, 'f', 6)
                       .arg(plan.portals.size())
                       .arg(plan.tools.size())
                       .arg(result.cancelled ? QStringLiteral("（已取消）") : QString()));
    updateStartEnabled();
}

void MainWindow::stopMultiFarmForShutdown()
{
    m_multiFarmCancel.store(true, std::memory_order_relaxed);
    if (m_multiThread.joinable()) m_multiThread.join();
    m_multiFarmSearching = false;
}
