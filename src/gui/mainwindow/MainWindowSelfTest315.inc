// v3.15.0：新模式 GUI 自检（图案搜索 / 农场搜索 / 单人 / 多人）。
// 旧方形密度自检保留在 MainWindowSelfTest.inc，仅 SLIME_LEGACY_SELFTEST=1 时运行。

int MainWindow::runSelfTest315()
{
    m_uiQuiet = true;
    int fail = 0;
    const auto check = [&](bool ok, const char* name) {
        if (!ok) {
            ++fail;
            std::fprintf(stderr, "[UI315 FAIL] %s\n", name);
        }
    };
    showPage(kPageSearch);
    if (m_w->javaRadio) m_w->javaRadio->setChecked(true);
    onVersionChanged();
    if (m_w->seedEdit) m_w->seedEdit->setText(QStringLiteral("12345"));
    if (m_w->multiCenterX) m_w->multiCenterX->setValue(0);
    if (m_w->multiCenterZ) m_w->multiCenterZ->setValue(0);
    if (m_w->multiSearchHalf) m_w->multiSearchHalf->setValue(256);
    if (m_w->multiScatterHalf) m_w->multiScatterHalf->setValue(64);
    if (m_w->multiPortalCount) m_w->multiPortalCount->setValue(2);
    if (m_w->multiInfiniteTime) m_w->multiInfiniteTime->setChecked(false);
    if (m_w->multiTimeMinutes) m_w->multiTimeMinutes->setValue(1);

    // 1) 搜索大类与农场子模式标签
    check(m_w->strictRadio && m_w->densityRadio, "两类搜索单选存在");
    if (m_w->strictRadio && m_w->densityRadio) {
        check(m_w->strictRadio->text().contains(QStringLiteral("图案搜索")),
              "一级分类：图案搜索");
        check(m_w->densityRadio->text().contains(QStringLiteral("农场搜索")),
              "一级分类：农场搜索");
    }
    if (m_w->shapeRingRadio && m_w->shapeSquareRadio) {
        check(m_w->shapeRingRadio->text().contains(QStringLiteral("单人农场")),
              "农场子类：单人农场");
        check(m_w->shapeSquareRadio->text().contains(QStringLiteral("多人农场")),
              "农场子类：多人农场");
    }

    // 2) 图案模式
    if (m_w->strictRadio) m_w->strictRadio->setChecked(true);
    updateSearchShapeEnabled();
    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
    check(m_w->strictPanel && m_w->strictPanel->isVisible(), "图案：编辑器可见");
    check(m_w->shapeRow && !m_w->shapeRow->isVisible(), "图案：农场类型隐藏");
    check(m_w->multiFarmPanel && !m_w->multiFarmPanel->isVisible(), "图案：多人面板隐藏");

    // 3) 单人农场
    if (m_w->densityRadio) m_w->densityRadio->setChecked(true);
    if (m_w->shapeRingRadio) m_w->shapeRingRadio->setChecked(true);
    updateSearchShapeEnabled();
    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
    check(m_w->ringOpts && m_w->ringOpts->isVisible(), "单人：环形选项可见");
    check(m_w->multiFarmPanel && !m_w->multiFarmPanel->isVisible(), "单人：多人面板隐藏");
    check(m_w->smartRange && !m_w->smartRange->isVisible(), "单人：智能范围隐藏");

    // 4) 多人农场面板 + 输入校验
    if (m_w->shapeSquareRadio) m_w->shapeSquareRadio->setChecked(true);
    updateSearchShapeEnabled();
    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
    check(m_w->multiFarmPanel && m_w->multiFarmPanel->isVisible(), "多人：专用面板可见");
    check(m_w->requirementGroup && !m_w->requirementGroup->isVisible(), "多人：普通要求隐藏");
    check(m_w->searchMethodGroup && !m_w->searchMethodGroup->isVisible(), "多人：算法组隐藏");
    check(m_w->multiCenterX && m_w->multiSearchHalf && m_w->multiScatterHalf &&
              m_w->multiPortalCount && m_w->multiTimeMinutes && m_w->multiInfiniteTime,
          "多人：搜索中心/大小/K/时间预算控件存在");
    updateStartEnabled();
    check(m_w->start && m_w->start->isEnabled(), "多人：合法输入开始可用");
    if (m_w->multiPortalCount) m_w->multiPortalCount->setValue(100000);
    updateStartEnabled();
    check(m_w->start && !m_w->start->isEnabled(), "多人：非法 K 开始禁用");
    if (m_w->multiPortalCount) m_w->multiPortalCount->setValue(2);
    updateStartEnabled();

    // 4.5) 单人农场（原环形搜索）仍可用
    if (m_w->shapeRingRadio) m_w->shapeRingRadio->setChecked(true);
    updateSearchShapeEnabled();
    if (m_w->seedEdit) m_w->seedEdit->setText(QStringLiteral("12345"));
    if (m_w->minX) m_w->minX->setValue(-20);
    if (m_w->maxX) m_w->maxX->setValue(20);
    if (m_w->minZ) m_w->minZ->setValue(-20);
    if (m_w->maxZ) m_w->maxZ->setValue(20);
    if (m_w->targetCount) m_w->targetCount->setValue(1);
    m_lastAfk.clear();
    runRingSearch();
    const bool ringOk = waitForRingSearchIdle(30000);
    check(ringOk, "单人农场：环形搜索完成");
    check(!m_lastAfk.empty(), "单人农场：得到挂机点候选");

    // 5) 多人农场真实小范围搜索
    m_multiPlans.clear();
    if (m_w->seedEdit) m_w->seedEdit->setText(QStringLiteral("0"));
    runMultiFarmSearch();
    bool finished = false;
    for (int waited = 0; waited < 60000; waited += 25) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        if (!m_multiFarmSearching) { finished = true; break; }
        QThread::msleep(10);
    }
    check(finished, "多人：后台搜索结束");
    check(!m_multiPlans.empty(), "多人：至少一个已知最优结果");
    if (!m_multiPlans.empty()) {
        const auto& plan = m_multiPlans.front();
        check(plan.portals.size() == 2, "多人：K=2 传送门");
        check(plan.windows.size() == 2, "多人：2 个窗口");
        check(plan.score > 0.0, "多人：有效得分 > 0");
        check(plan.smallMaxX >= plan.smallMinX && plan.smallMaxZ >= plan.smallMinZ,
              "多人：小方形范围合法");
        check(static_cast<int>(m_multiPlans.size()) <= 20, "多人：同分结果最多 20 个");
        for (const auto& p : plan.portals) {
            check(p.overX == p.netherX * 8 && p.overZ == p.netherZ * 8,
                  "多人：地狱 X/Z 与主世界中心映射一致");
        }
        check(m_w->resultView && m_w->resultView->toPlainText().contains(QStringLiteral("收集传送门")),
              "多人：结果文本包含传送门组");
        check(m_w->resultView && m_w->resultView->toPlainText().contains(QStringLiteral("挂机点")),
              "多人：结果文本包含挂机点组");
        if (m_map) {
            const auto overlay = m_map->multiFarmOverlay();
            check(overlay.active && !overlay.windows.empty(), "多人：地图覆盖层激活");
        } else {
            check(false, "多人：地图控件存在");
        }
    }

    // 6) 取消/超时仍返回结果：再启动后立即取消
    if (m_w->multiSearchHalf) m_w->multiSearchHalf->setValue(512);
    if (m_w->multiScatterHalf) m_w->multiScatterHalf->setValue(256);
    if (m_w->multiPortalCount) m_w->multiPortalCount->setValue(8);
    if (m_w->multiInfiniteTime) m_w->multiInfiniteTime->setChecked(true);
    updateStartEnabled();
    runMultiFarmSearch();
    cancelSearch();
    bool cancelFinished = false;
    for (int waited = 0; waited < 60000; waited += 25) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        if (!m_multiFarmSearching) { cancelFinished = true; break; }
        QThread::msleep(10);
    }
    check(cancelFinished, "多人：取消后搜索结束");
    check(!m_multiPlans.empty(), "多人：取消后仍有已知最优结果");

    const char* shot = std::getenv("SLIME_SELFTEST_SHOT");
    if (shot && *shot) {
        if (grab().save(QString::fromLocal8Bit(shot)))
            std::fprintf(stderr, "[UI315] screenshot=%s\n", shot);
    }
    m_uiQuiet = false;
    if (fail == 0) {
        std::printf("[UI315] ALL PASS\n");
        return 0;
    }
    std::printf("[UI315] FAIL %d\n", fail);
    return 1;
}

// v3.15.0：多人农场无界面探针（环境变量驱动）。
int MainWindow::runMultiFarmProbe()
{
    auto envInt = [](const char* name, int def) {
        const char* v = std::getenv(name);
        return v && *v ? std::atoi(v) : def;
    };
    const char* seed = std::getenv("SLIME_MULTI_SEED");
    if (!seed || !*seed) seed = "0";
    m_uiQuiet = true;
    showPage(kPageSearch);
    if (m_w->javaRadio) m_w->javaRadio->setChecked(true);
    onVersionChanged();
    if (m_w->seedEdit) m_w->seedEdit->setText(QString::fromUtf8(seed));
    if (m_w->densityRadio) m_w->densityRadio->setChecked(true);
    if (m_w->shapeSquareRadio) m_w->shapeSquareRadio->setChecked(true);
    updateSearchShapeEnabled();
    if (m_w->multiCenterX) m_w->multiCenterX->setValue(envInt("SLIME_MULTI_CENTER_X", 0));
    if (m_w->multiCenterZ) m_w->multiCenterZ->setValue(envInt("SLIME_MULTI_CENTER_Z", 0));
    if (m_w->multiSearchHalf) m_w->multiSearchHalf->setValue(envInt("SLIME_MULTI_SEARCH_HALF", 256));
    if (m_w->multiScatterHalf) m_w->multiScatterHalf->setValue(envInt("SLIME_MULTI_SCATTER_HALF", 64));
    if (m_w->multiPortalCount) m_w->multiPortalCount->setValue(envInt("SLIME_MULTI_K", 2));
    if (m_w->multiInfiniteTime) m_w->multiInfiniteTime->setChecked(false);
    if (m_w->multiTimeMinutes) m_w->multiTimeMinutes->setValue(envInt("SLIME_MULTI_MINUTES", 1));
    const int timeoutMs = envInt("SLIME_MULTI_TIMEOUT_MS", 120000);
    std::fprintf(stderr, "[MULTIPROBE] start seed=%s center=(%d,%d) half=%d scatter=%d K=%d minutes=%d\n",
                 seed, envInt("SLIME_MULTI_CENTER_X", 0), envInt("SLIME_MULTI_CENTER_Z", 0),
                 envInt("SLIME_MULTI_SEARCH_HALF", 256), envInt("SLIME_MULTI_SCATTER_HALF", 64),
                 envInt("SLIME_MULTI_K", 2), envInt("SLIME_MULTI_MINUTES", 1));
    runMultiFarmSearch();
    bool finished = false;
    for (int waited = 0; waited < timeoutMs; waited += 50) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        if (!m_multiFarmSearching) { finished = true; break; }
        QThread::msleep(50);
    }
    std::fprintf(stderr, "[MULTIPROBE] done finished=%d plans=%zu\n", finished ? 1 : 0,
                 m_multiPlans.size());
    bool uiOk = finished && !m_multiPlans.empty();
    if (uiOk) {
        const auto& p = m_multiPlans.front();
        std::fprintf(stderr,
                     "[MULTIPROBE] RESULT score=%.6f scaled=%lld portals=%zu tools=%zu small=[%d,%d..%d,%d]\n",
                     p.score, static_cast<long long>(p.scoreScaled), p.portals.size(), p.tools.size(),
                     p.smallMinX, p.smallMinZ, p.smallMaxX, p.smallMaxZ);
        for (size_t i = 0; i < p.portals.size(); ++i)
            std::fprintf(stderr, "[MULTIPROBE] PORTAL #%zu nether=(%d,%d) over=(%d,%d)\n", i + 1,
                         p.portals[i].netherX, p.portals[i].netherZ, p.portals[i].overX,
                         p.portals[i].overZ);
        const size_t top = p.tools.size() < 10 ? p.tools.size() : 10;
        for (size_t i = 0; i < top; ++i)
            std::fprintf(stderr, "[MULTIPROBE] TOOL #%zu (%d,%d,%d)\n", i + 1, p.tools[i].x,
                         p.tools[i].y, p.tools[i].z);
        if (m_w->resultView) {
            const QString report = m_w->resultView->toPlainText();
            std::fprintf(stderr, "[MULTIPROBE] REPORT_BEGIN\n%s\n[MULTIPROBE] REPORT_END\n",
                         report.toUtf8().constData());
        }
    }
    if (m_map) {
        const auto overlay = m_map->multiFarmOverlay();
        uiOk = uiOk && overlay.active && !overlay.windows.empty();
        std::fprintf(stderr, "[MULTIPROBE] MAP overlay=%d windows=%zu portals=%zu tools=%zu\n",
                     overlay.active ? 1 : 0, overlay.windows.size(), overlay.portalCenters.size(),
                     overlay.tools.size());
    } else {
        uiOk = false;
    }
    if (m_w->resultView) {
        const QString report = m_w->resultView->toPlainText();
        const bool reportOk = report.contains(QStringLiteral("收集传送门")) &&
                              report.contains(QStringLiteral("挂机点"));
        uiOk = uiOk && reportOk;
        std::fprintf(stderr, "[MULTIPROBE] REPORT ok=%d chars=%d\n", reportOk ? 1 : 0,
                     report.size());
    }
    const char* shot = std::getenv("SLIME_MULTI_SHOT");
    if (shot && *shot) {
        const QString path = QString::fromLocal8Bit(shot);
        if (grab().save(path)) std::fprintf(stderr, "[MULTIPROBE] screenshot=%s\n", shot);
    }
    std::fprintf(stderr, "[MULTIPROBE] UI_OK=%d\n", uiOk ? 1 : 0);
    return uiOk ? 0 : 1;
}
