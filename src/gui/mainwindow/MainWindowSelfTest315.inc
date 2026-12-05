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
    check(m_w->strictRadio && m_w->farmRadio, "两类搜索单选存在");
    if (m_w->strictRadio && m_w->farmRadio) {
        check(m_w->strictRadio->text().contains(QStringLiteral("图案搜索")),
              "一级分类：图案搜索");
        check(m_w->farmRadio->text().contains(QStringLiteral("农场搜索")),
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
    if (m_w->farmRadio) m_w->farmRadio->setChecked(true);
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
    updateMultiFarmEstimate();
    check(m_w->multiEstimate && !m_w->multiEstimate->text().isEmpty() &&
              m_w->multiEstimate->text().contains(QStringLiteral("预计耗时")),
          "多人：全图耗时估计可见");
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
    // 4.5 的单人测试切回了环形；这里必须先切回多人农场，否则会在单人UI下启动多人搜索。
    if (m_w->farmRadio) m_w->farmRadio->setChecked(true);
    if (m_w->shapeSquareRadio) m_w->shapeSquareRadio->setChecked(true);
    updateSearchShapeEnabled();
    QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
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

    // 7) 模式切换必须清空多人农场结果/地图覆盖层
    if (m_w->shapeRingRadio) m_w->shapeRingRadio->setChecked(true);
    updateSearchShapeEnabled();
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    const bool resultCleared = !m_w->resultView || m_w->resultView->toPlainText().isEmpty();
    const bool overlayCleared = !m_map || !m_map->multiFarmOverlay().active;
    check(resultCleared, "切换模式后多人结果文本已清空");
    check(overlayCleared, "切换模式后多人地图覆盖层已清空");

    // ================= v3.15.x（搜索页 UI 修复回归断言） =================
    // 覆盖用户反馈的五项：半径行间距、左栏按宽度换行、多人农场输入单位、
    // 结果列表紧凑/自适应列宽、浅色模式高亮行白字白底（点击后无法恢复）。
    {
        const QString keepTheme = m_settings.theme;
        // 证据模式：SLIME_UI315_SHOT_DIR=<目录> 时把关键状态截图保存（便于人工复核修复效果）。
        const QString shotDir = qEnvironmentVariable("SLIME_UI315_SHOT_DIR");
        const auto maybeShot = [this, &shotDir](const QString& tag, QWidget* w) {
            if (shotDir.isEmpty()) return;
            QDir().mkpath(shotDir);
            QCoreApplication::processEvents(QEventLoop::AllEvents, 60);
            const auto pm = (w ? w : this)->grab();
            const QString path = shotDir + QLatin1Char('/') + tag + QStringLiteral(".png");
            if (pm.save(path)) std::fprintf(stderr, "[UI315] evidence=%s\n", path.toUtf8().constData());
        };
        m_settings.theme = QStringLiteral("light");
        applyThemeFromSettings();
        showPage(kPageSearch);
        if (m_w->farmRadio) m_w->farmRadio->setChecked(true);
        if (m_w->shapeRingRadio) m_w->shapeRingRadio->setChecked(true);
        updateSearchShapeEnabled();
        if (m_w->seedEdit) m_w->seedEdit->setText(QStringLiteral("12345"));
        if (m_w->rangeRadius) m_w->rangeRadius->setValue(1875000);
        resize(1280, 860);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 200);

        // 1) 半径行间距 + 左栏按宽度换行 / 无横向滚动
        QLabel* radiusLabel = findChild<QLabel*>(QStringLiteral("rangeRadiusLabel"));
        check(radiusLabel != nullptr, "布局：半径标签存在");
        if (radiusLabel && m_w->rangeRadius) {
            const int gap = m_w->rangeRadius->mapTo(this, QPoint(0, 0)).x() -
                            radiusLabel->mapTo(this, QPoint(radiusLabel->width(), 0)).x();
            check(gap >= 2 && gap <= 20, "布局：半径标签与输入框间距正常（2~20px）");
            check(radiusLabel->width() <= radiusLabel->sizeHint().width() + 4, "布局：半径标签未被拉伸");
        }
        QScrollBar* hscroll = m_w->mainScroll ? m_w->mainScroll->horizontalScrollBar() : nullptr;
        check(hscroll != nullptr, "布局：搜索页滚动区存在");
        const auto checkLeftPanelFits = [&](const char* name) {
            if (!m_w->mainScroll) return;
            QWidget* host = m_w->mainScroll->widget();
            const int vpw = m_w->mainScroll->viewport()->width();
            check(hscroll && hscroll->maximum() == 0, name);
            check(host && host->width() <= vpw + 2, "布局：左栏内容宽度不超过可视宽度");
            bool noClip = true;
            if (host) {
                for (QLabel* l : host->findChildren<QLabel*>()) {
                    if (!l || !l->isVisible() || l->text().isEmpty()) continue;
                    const QFontMetrics lfm(l->font());
                    if (!l->wordWrap() && lfm.horizontalAdvance(l->text()) > l->width() + 2) noClip = false;
                }
            }
            check(noClip, "布局：搜索页长标签不截断");
        };
        checkLeftPanelFits("布局：搜索页左栏无横向滚动条（1280 宽）");
        check(m_w->rangeHint && m_w->rangeHint->wordWrap(), "布局：范围提示开启自动换行");
        const auto rangeHintNotClipped = [&]() {
            if (!m_w->rangeHint) return;
            const QFontMetrics fm(m_w->rangeHint->font());
            const int need = fm.boundingRect(QRect(0, 0, (std::max)(1, m_w->rangeHint->width()), 100000),
                                              Qt::TextWordWrap, m_w->rangeHint->text())
                                 .height();
            check(m_w->rangeHint->height() + 1 >= need, "布局：范围提示换行后高度足够（不裁剪）");
        };
        rangeHintNotClipped();
        maybeShot(QStringLiteral("ui315_01_search_wide_light"),
                  (m_w->mainScroll ? static_cast<QWidget*>(m_w->mainScroll) : static_cast<QWidget*>(this)));
        resize(1000, 650);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 200);
        checkLeftPanelFits("布局：搜索页左栏无横向滚动条（1000 宽）");
        rangeHintNotClipped();
        maybeShot(QStringLiteral("ui315_02_search_narrow_light"),
                  (m_w->mainScroll ? static_cast<QWidget*>(m_w->mainScroll) : static_cast<QWidget*>(this)));
        resize(1280, 860);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 150);
        // 历史回归：Key 枚举错位曾把整段说明塞进「环形扫描」下拉项（宽度 787px，撑宽左栏）。
        if (m_w->ringScanCombo)
            check(m_w->ringScanCombo->minimumSizeHint().width() < 300, "布局：环形扫描下拉宽度正常");

        // 2) 多人农场数值输入带单位
        if (m_w->shapeSquareRadio) m_w->shapeSquareRadio->setChecked(true);
        updateSearchShapeEnabled();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 150);
        if (m_w->multiFarmPanel) {
            int unitBlocks = 0;
            int unitCount = 0;
            int unitMinutes = 0;
            const auto labels = m_w->multiFarmPanel->findChildren<QLabel*>();
            for (QLabel* l : labels) {
                if (!l) continue;
                if (l->text() == slime::ui::t("ui.multiFarm.unit.blocks")) ++unitBlocks;
                else if (l->text() == slime::ui::t("ui.multiFarm.unit.count")) ++unitCount;
                else if (l->text() == slime::ui::t("ui.multiFarm.unit.minutes")) ++unitMinutes;
            }
            check(unitBlocks >= 3, "多人农场：坐标/边长输入带「方块」单位");
            check(unitCount >= 1, "多人农场：撒点数 K 带单位");
            check(unitMinutes >= 1, "多人农场：时间预算带「分钟」单位");
            maybeShot(QStringLiteral("ui315_03_multi_farm_units"), m_w->multiFarmPanel);
            if (m_w->multiPortalCount) {
                const int keep = m_w->multiPortalCount->value();
                m_w->multiPortalCount->setValue(3);
                check(m_w->multiPortalCount->value() == 3, "多人农场：K 值读写解析不变");
                m_w->multiPortalCount->setValue(keep);
            }
        }

        // 3) 结果列表：紧凑行高 + 按数据自适应列宽 + 浅色模式高亮行可读
        if (m_w->farmRadio) m_w->farmRadio->setChecked(true);
        if (m_w->shapeRingRadio) m_w->shapeRingRadio->setChecked(true);
        updateSearchShapeEnabled();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 120);
        m_lastAfk.clear();
        m_lastOutcome = SearchOutcome{};
        m_lastInfo = RunInfo{};
        for (int i = 0; i < 6; ++i) {
            slime::AfkCandidate c;
            c.x = -136 + i * 32;
            c.z = 47 + i * 16;
            c.coveredBlocks = 7303 - i * 11;
            c.coveredWeight = 7232.0 - i * 9.5;
            c.coveragePercent = 18.4 - i * 0.3;
            c.coveredChunks = 37 - i;
            c.hasHeight = true;
            c.bestHeight = 13 + i;
            c.afkBaseY = -63;
            c.effectiveArea = 14663.7 - i * 20.0;
            c.heightBlocks = 7303 - i * 11;
            m_lastAfk.push_back(c);
            MatchResult r;
            r.minX = -9 + i;
            r.maxX = -3 + i;
            r.minZ = 2 + i;
            r.maxZ = 8 + i;
            m_lastOutcome.results.push_back(r);
        }
        m_lastOutcome.ok = true;
        m_lastOutcome.totalFound = 6;
        m_lastOutcome.stats.scannedChunks = 20000000;
        m_lastOutcome.stats.totalMs = 2422.0;
        m_lastOutcome.stats.threadsUsed = 10;
        m_activeResultOriginal = -1;
        fillResultTable();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 150);
        QTableWidget* tb = m_w->resultTable;
        check(tb && tb->rowCount() == 6, "结果列表：合成结果行数正确");
        if (tb && tb->rowCount() > 0) {
            check(tb->rowHeight(0) <= 28, "结果列表：行高紧凑（≤28px）");
            check(!tb->horizontalHeader()->stretchLastSection(), "结果列表：末列不再拉伸吃满宽度");
            bool fitsAll = true;
            const QFontMetrics hfm(tb->horizontalHeader()->font());
            const QFontMetrics vfm(tb->font());
            for (int c = 0; c < tb->columnCount(); ++c) {
                if (tb->isColumnHidden(c)) continue;
                if (const QTableWidgetItem* hdr = tb->horizontalHeaderItem(c)) {
                    if (hfm.horizontalAdvance(hdr->text()) + 6 > tb->columnWidth(c)) fitsAll = false;
                }
                for (int r = 0; r < tb->rowCount(); ++r) {
                    const QTableWidgetItem* it = tb->item(r, c);
                    if (!it) continue;
                    const QString text =
                        (c == 2 || c == 3 || c == 4)
                            ? QString::number(it->data(Qt::DisplayRole).toDouble(), 'f', 1)
                            : it->data(Qt::DisplayRole).toString();
                    if (vfm.horizontalAdvance(text) + 6 > tb->columnWidth(c)) fitsAll = false;
                }
            }
            check(fitsAll, "结果列表：列宽容纳表头与单元格文本（不截断）");
            // 高亮行像素检测：绿底（#2E7D32）+ 白字在浅色模式下必须同时可见。
            const auto rowPixels = [tb](int row, int* green, int* ink, int* bright) {
                *green = 0;
                *ink = 0;
                *bright = 0;
                const QTableWidgetItem* it = tb->item(row, 0);
                if (!it) return;
                tb->viewport()->repaint();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
                const QImage img = tb->viewport()->grab().toImage();
                const QRect ir = tb->visualItemRect(it);
                for (int y = ir.top() + 2; y < ir.bottom() - 1; ++y) {
                    for (int x = ir.left() + 2; x < ir.right() - 1; ++x) {
                        if (!img.rect().contains(x, y)) continue;
                        const QColor col = img.pixelColor(x, y);
                        const int lum = (col.red() * 299 + col.green() * 587 + col.blue() * 114) / 1000;
                        if (lum < 128) ++*ink;
                        if (lum > 200) ++*bright;
                        if (col.green() > 100 && col.red() < 80 && col.blue() < 80) ++*green;
                    }
                }
            };
            int green = 0;
            int ink = 0;
            int bright = 0;
            rowPixels(1, &green, &ink, &bright);
            check(green < 20, "结果列表：未高亮行无绿底");
            check(ink > 3, "结果列表：浅色模式普通行文字可见");
            m_activeResultOriginal = 1;
            applyResultRowHighlight();
            QCoreApplication::processEvents(QEventLoop::AllEvents, 120);
            rowPixels(1, &green, &ink, &bright);
            check(green > 200, "结果列表：点击结果后高亮行绿底可见");
            check(bright > 3, "结果列表：高亮行白字可见（浅色模式不再白字白底）");
            maybeShot(QStringLiteral("ui315_04_result_highlight_light"), tb);
            m_activeResultOriginal = -1;
            applyResultRowHighlight();
            QCoreApplication::processEvents(QEventLoop::AllEvents, 120);
            rowPixels(1, &green, &ink, &bright);
            check(green < 20 && ink > 3, "结果列表：取消高亮后恢复浅色正常文字");
            maybeShot(QStringLiteral("ui315_05_result_highlight_cancelled"), tb);
            m_settings.theme = QStringLiteral("dark");
            applyThemeFromSettings();
            QCoreApplication::processEvents(QEventLoop::AllEvents, 200);
            m_activeResultOriginal = 1;
            applyResultRowHighlight();
            QCoreApplication::processEvents(QEventLoop::AllEvents, 120);
            rowPixels(1, &green, &ink, &bright);
            check(green > 200 && bright > 3, "结果列表：深色模式高亮绿底白字可见");
            m_settings.theme = QStringLiteral("light");
            applyThemeFromSettings();
            QCoreApplication::processEvents(QEventLoop::AllEvents, 200);
            m_activeResultOriginal = -1;
            applyResultRowHighlight();
        }
        // 收尾：清除合成结果、恢复主题与单人农场视图。
        clearResultsForNewSearch();
        m_lastAfk.clear();
        m_lastOutcome = SearchOutcome{};
        if (m_w->shapeRingRadio) m_w->shapeRingRadio->setChecked(true);
        updateSearchShapeEnabled();
        m_settings.theme = keepTheme;
        applyThemeFromSettings();
        resize(1280, 860);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 150);
    }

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
    if (m_w->farmRadio) m_w->farmRadio->setChecked(true);
    if (m_w->shapeSquareRadio) m_w->shapeSquareRadio->setChecked(true);
    updateSearchShapeEnabled();
    if (m_w->multiCenterX) m_w->multiCenterX->setValue(envInt("SLIME_MULTI_CENTER_X", 0));
    if (m_w->multiCenterZ) m_w->multiCenterZ->setValue(envInt("SLIME_MULTI_CENTER_Z", 0));
    if (m_w->multiSearchHalf) m_w->multiSearchHalf->setValue(envInt("SLIME_MULTI_SEARCH_HALF", 256));
    if (m_w->multiScatterHalf) m_w->multiScatterHalf->setValue(envInt("SLIME_MULTI_SCATTER_HALF", 64));
    if (m_w->multiPortalCount) m_w->multiPortalCount->setValue(envInt("SLIME_MULTI_K", 2));
    if (m_w->multiInfiniteTime) m_w->multiInfiniteTime->setChecked(false);
    if (m_w->multiTimeMinutes) m_w->multiTimeMinutes->setValue(envInt("SLIME_MULTI_MINUTES", 1));
    // v3.15.x（perf-multi-farm）：探针可指定位置评估线程数（缺省沿用当前控件值=逻辑核心数）。
    if (m_w->threads && std::getenv("SLIME_MULTI_THREADS"))
        m_w->threads->setValue(envInt("SLIME_MULTI_THREADS", m_w->threads->value()));
    // v3.15.x（perf-multi-farm）：探针可指定算法档位（0=全量精确，1=快速全图）。
    if (m_w->multiMode) m_w->multiMode->setCurrentIndex(envInt("SLIME_MULTI_MODE", 0) == 0 ? 0 : 1);
    if (m_w->gpuCheck && envInt("SLIME_MULTI_GPU", 0) != 0) {
        if (!m_w->gpuCheck->isChecked()) m_w->gpuCheck->setChecked(true);
        if (!m_gpuAvailable) ensureGpuScanOnce(true);
    }
    std::fprintf(stderr, "[MULTIPROBE] gpu_check=%d gpu_available=%d gpu_obj=%d env_gpu=%d\n",
                 (m_w->gpuCheck && m_w->gpuCheck->isChecked()) ? 1 : 0, m_gpuAvailable ? 1 : 0,
                 m_gpuScan ? 1 : 0, envInt("SLIME_MULTI_GPU", 0));
    updateMultiFarmEstimate();
    std::fprintf(stderr, "[MULTIPROBE] estimate=%s\n",
                 m_w->multiEstimate ? m_w->multiEstimate->text().toUtf8().constData() : "-");
    const int timeoutMs = envInt("SLIME_MULTI_TIMEOUT_MS", 120000);
    std::fprintf(stderr, "[MULTIPROBE] start seed=%s center=(%d,%d) half=%d scatter=%d K=%d minutes=%d threads=%d mode=%d\n",
                 seed, envInt("SLIME_MULTI_CENTER_X", 0), envInt("SLIME_MULTI_CENTER_Z", 0),
                 envInt("SLIME_MULTI_SEARCH_HALF", 256), envInt("SLIME_MULTI_SCATTER_HALF", 64),
                 envInt("SLIME_MULTI_K", 2), envInt("SLIME_MULTI_MINUTES", 1),
                 m_w->threads ? m_w->threads->value() : 0,
                 m_w->multiMode ? m_w->multiMode->currentIndex() : 0);
    QElapsedTimer searchTimer;
    searchTimer.start();
    runMultiFarmSearch();
    bool finished = false;
    bool loggedProgress = false;
    bool loggedInterim = false;
    for (int waited = 0; waited < timeoutMs; waited += 50) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        if (!loggedProgress && waited >= 500 && m_w->progressInfo) {
            loggedProgress = true;
            std::fprintf(stderr, "[MULTIPROBE] progress_info=%s\n",
                         m_w->progressInfo->text().toUtf8().constData());
        }
        if (!loggedInterim && waited >= 1500 && m_w->resultView) {
            const QString interim = m_w->resultView->toPlainText();
            if (interim.contains(QStringLiteral("搜索中"))) {
                loggedInterim = true;
                std::fprintf(stderr, "[MULTIPROBE] interim_list_chars=%d\n", interim.size());
            }
        }
        if (!m_multiFarmSearching) { finished = true; break; }
        QThread::msleep(50);
    }
    std::fprintf(stderr, "[MULTIPROBE] done finished=%d plans=%zu search_ms=%lld\n", finished ? 1 : 0,
                 m_multiPlans.size(), static_cast<long long>(searchTimer.elapsed()));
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


// v3.15.0：新的自检入口（旧的方形密度自检已删除）。
int MainWindow::runSelfTest()
{
    return runSelfTest315();
}

int MainWindow::runRingProbe()
{
    auto envInt = [](const char* name, int def) {
        const char* v = std::getenv(name);
        return v && *v ? std::atoi(v) : def;
    };
    const char* seed = std::getenv("SLIME_PROBE_SEED");
    if (!seed || !*seed) {
        std::fprintf(stderr, "[PROBE] SLIME_PROBE_SEED required\n");
        return 2;
    }
    const int mode = envInt("SLIME_PROBE_MODE", 3);
    const int inner = envInt("SLIME_PROBE_INNER", 24);
    const int outer = envInt("SLIME_PROBE_OUTER", 128);
    const int target = envInt("SLIME_PROBE_TARGET", 1);
    const int range = envInt("SLIME_PROBE_RANGE", 1875000);
    const int timeoutMs = envInt("SLIME_PROBE_TIMEOUT_MS", 1200000);
    m_uiQuiet = true;
    showPage(kPageSearch);
    const char* verText = std::getenv("SLIME_PROBE_VERSION");
    const bool probeBedrock = verText && std::string(verText) == "bedrock";
    if (probeBedrock) {
        if (m_w->bedrockRadio) m_w->bedrockRadio->setChecked(true);
    } else {
        if (m_w->javaRadio) m_w->javaRadio->setChecked(true);
    }
    onVersionChanged();
    if (m_w->seedEdit) m_w->seedEdit->setText(probeBedrock ? QStringLiteral("0") : QString::fromUtf8(seed));
    // v3.15.x：普通（窗口）搜索探针 —— 用于批量采集各组合的真实耗时样本/验证内置组合函数。
    const bool searchProbe = std::getenv("SLIME_PROBE_SEARCH") &&
                             std::string(std::getenv("SLIME_PROBE_SEARCH")) == "1";
    if (searchProbe) {
        const char* modeName = std::getenv("SLIME_PROBE_MODE_UI");
        const bool strictMode = modeName && std::string(modeName) == "strict";
        if (strictMode) {
            if (m_w->strictRadio) m_w->strictRadio->setChecked(true);
        } else if (m_w->farmRadio) {
            m_w->farmRadio->setChecked(true);
        }
        const int threads = envInt("SLIME_PROBE_THREADS", 0);
        if (m_w->threads && threads > 0) m_w->threads->setValue(threads);
        const int scTarget = envInt("SLIME_PROBE_TARGET", 1);
        if (m_w->targetCount) m_w->targetCount->setValue(scTarget);
        const bool useCache = envInt("SLIME_PROBE_CACHE", 0) != 0;
        if (m_w->useCache) m_w->useCache->setChecked(useCache);
        if (m_w->stopAtTarget) m_w->stopAtTarget->setChecked(envInt("SLIME_PROBE_STOP", 0) != 0);
        if (m_w->smartRange) m_w->smartRange->setChecked(false);
        const bool gpuWanted = envInt("SLIME_PROBE_GPU", 0) != 0;
        if (m_w->gpuCheck) {
            m_w->gpuCheck->setChecked(gpuWanted);
            if (gpuWanted) ensureGpuScanOnce();
        }
        if (m_w->minX) m_w->minX->setValue(-range);
        if (m_w->maxX) m_w->maxX->setValue(range);
        if (m_w->minZ) m_w->minZ->setValue(-range);
        if (m_w->maxZ) m_w->maxZ->setValue(range);
        const int timeout = envInt("SLIME_PROBE_TIMEOUT_MS", 600000);
        std::fprintf(stderr,
                     "[SEARCHPROBE] start version=%s seed=%s ui=%s range=%d threads=%d target=%d "
                     "gpu=%d cache=%d timeout_ms=%d\n",
                     probeBedrock ? "bedrock" : "java", seed, strictMode ? "pattern" : "farm",
                     range, m_w->threads ? m_w->threads->value() : 0,
                     m_w->targetCount ? m_w->targetCount->value() : 0, gpuWanted ? 1 : 0,
                     useCache ? 1 : 0, timeout);
        startSearch();
        bool finished = false;
        for (int waited = 0; waited < timeout; waited += 50) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            if (!m_running) {
                finished = true;
                break;
            }
            QThread::msleep(50);
        }
        const double actualMs = m_lastOutcome.stats.totalMs;
        std::fprintf(stderr,
                     "[SEARCHPROBE] done finished=%d actual_ms=%.1f actual_s=%.2f results=%zu "
                     "scanned=%lld totalFound=%d gpuScan=%d gpuMatch=%d cacheFillSkipped=%d\n",
                     finished ? 1 : 0, actualMs, actualMs / 1000.0, m_lastOutcome.results.size(),
                     static_cast<long long>(m_lastOutcome.stats.scannedChunks),
                     m_lastOutcome.totalFound, m_lastOutcome.gpuScanUsed ? 1 : 0,
                     m_lastOutcome.gpuMatchUsed ? 1 : 0, m_lastOutcome.cacheFillSkipped ? 1 : 0);
        return finished ? 0 : 1;
    }
    if (m_w->farmRadio) m_w->farmRadio->setChecked(true);
    if (m_w->shapeRingRadio) m_w->shapeRingRadio->setChecked(true);
    updateSearchShapeEnabled();
    if (m_w->ringScanCombo) {
        const int idx = m_w->ringScanCombo->findData(mode);
        if (idx >= 0) m_w->ringScanCombo->setCurrentIndex(idx);
    }
    if (m_w->targetCount) m_w->targetCount->setValue(target);
    if (m_w->minCoverage) m_w->minCoverage->setValue(0.0);
    if (m_w->simDistance) m_w->simDistance->setValue(8);
    m_settings.bedrockSimulationDistance = 8;
    if (m_w->gpuCheck) {
        if (!m_w->gpuCheck->isChecked()) m_w->gpuCheck->setChecked(true);
        ensureGpuScanOnce();   // 配置里已勾选时启动阶段不会初始化，这里强制探测一次
    }
    if (m_w->minX) m_w->minX->setValue(-range);
    if (m_w->maxX) m_w->maxX->setValue(range);
    if (m_w->minZ) m_w->minZ->setValue(-range);
    if (m_w->maxZ) m_w->maxZ->setValue(range);
    m_lastAfk.clear();
    std::fprintf(stderr, "[PROBE] start version=%s seed=%s mode=%d inner=%d outer=%d target=%d range=%d gpu=%d\n",
                 probeBedrock ? "bedrock" : "java", seed, mode, inner, outer, target, range,
                 m_gpuAvailable ? 1 : 0);
    runRingSearch();
    const bool ok = waitForRingSearchIdle(timeoutMs);
    std::fprintf(stderr, "[PROBE] done ok=%d candidates=%zu outer=%d\n", ok ? 1 : 0, m_lastAfk.size(),
                 m_lastRingOuter);
    const size_t top = m_lastAfk.size() < 10 ? m_lastAfk.size() : 10;
    for (size_t i = 0; i < top; ++i) {
        const auto& c = m_lastAfk[i];
        std::fprintf(stderr,
                     "[PROBE] RESULT rank=%zu x=%d z=%d blocks=%lld weight=%.6f hasHeight=%d H=%d "
                     "effArea=%.3f hBlocks=%lld\n",
                     i + 1, c.x, c.z, static_cast<long long>(c.coveredBlocks), c.coveredWeight,
                     c.hasHeight ? 1 : 0, c.bestHeight, c.effectiveArea,
                     static_cast<long long>(c.heightBlocks));
    }
    return ok ? 0 : 1;
}
