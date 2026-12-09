// v3.12.0：设置页/预设/更新提醒等 UI 逻辑。

void MainWindow::loadAppSettings()
{
    const auto path = appDirPath() / kConfigFileName;
    // 恢复跨进程耗时校准表（同配置实测速率）。
    {
        std::ifstream timing(path.parent_path() / "timing_calibration.tsv");
        if (timing) {
            const std::string text((std::istreambuf_iterator<char>(timing)),
                                   std::istreambuf_iterator<char>());
            slime::SlimeEngine::importTimingCalibration(text);
        }
    }
    AppSettings s = SettingsDialog::factoryDefaults();
    s.wheelAdjust = cfgBool(path, "settings.wheelAdjust", s.wheelAdjust);
    s.rememberWindow = cfgBool(path, "settings.rememberWindow", s.rememberWindow);
    s.autoRestart = cfgBool(path, "settings.autoRestart", s.autoRestart);
    s.defaultThreads = cfgInt(path, "settings.defaultThreads", s.defaultThreads);
    s.defaultTargetCount = cfgInt(path, "settings.defaultTargetCount", s.defaultTargetCount);
    s.defaultPreset = QString::fromStdString(cfgString(path, "settings.defaultPreset",
                                                       s.defaultPreset.toStdString()));
    s.defaultGpu = cfgBool(path, "settings.defaultGpu", s.defaultGpu);
    s.defaultStopAtTarget = cfgBool(path, "settings.defaultStopAtTarget", s.defaultStopAtTarget);
    s.autoLoadCache = cfgBool(path, "settings.autoLoadCache", s.autoLoadCache);
    s.cacheDir = QString::fromStdString(cfgString(path, "settings.cacheDir", ""));
    s.cacheMaxMB = cfgInt(path, "settings.cacheMaxMB", cfgInt(path, "cache.maxSizeMB", s.cacheMaxMB));
    s.logAtStartup = cfgBool(path, "settings.logAtStartup", s.logAtStartup);
    s.logLevel = cfgInt(path, "settings.logLevel", s.logLevel);
    s.logSubDir = QString::fromStdString(cfgString(path, "settings.logSubDir", "logs"));
    s.logKeepDays = cfgInt(path, "settings.logKeepDays", s.logKeepDays);
    // v3.3.6 新增设置项
    s.theme = QString::fromStdString(cfgString(path, "settings.theme", s.theme.toStdString()));
    // v3.5.20：语言 / 全屏方式（此前只写不读 ⇒ 语言设置不被记忆）
    s.language = QString::fromStdString(cfgString(path, "settings.language", s.language.toStdString()));
    // v3.14.1：Minecraft 26.x 版本表扩容后，旧配置的 id 0（原默认 1.21.3）
    // 一次性升级到当前默认最新版；其他显式版本 id 保持不变。
    {
        const int schema = cfgInt(path, "settings.mapVersionSchema", 0);
        int storedMapVersion = cfgInt(path, "settings.mapVersion", m_mapJavaVersionId);
        if (schema < 2 && storedMapVersion == 0) storedMapVersion = slime::defaultJavaVersionId();
        m_mapJavaVersionId = storedMapVersion;
    }
    s.fullscreenMode = QString::fromStdString(cfgString(path, "settings.fullscreenMode", s.fullscreenMode.toStdString()));
    s.soundOnComplete = cfgBool(path, "settings.soundOnComplete", s.soundOnComplete);
    s.soundVolume = cfgInt(path, "settings.soundVolume", s.soundVolume);
    s.showGpuReminder = cfgBool(path, "settings.showGpuReminder", s.showGpuReminder);
    s.largeRangeWarnChunks = cfgInt(path, "settings.largeRangeWarnChunks", s.largeRangeWarnChunks);
    s.logAutoScroll = cfgBool(path, "settings.logAutoScroll", s.logAutoScroll);
    s.logMaxLines = cfgInt(path, "settings.logMaxLines", s.logMaxLines);
    s.crashDump = cfgBool(path, "settings.crashDump", s.crashDump);
    s.debugMode = cfgBool(path, "settings.debugMode", s.debugMode);
    s.timingFitEnabled = cfgBool(path, "settings.timingFitEnabled", s.timingFitEnabled);
    // v3.3.9（任务书 二）：资源控制（CPU 占用率上限 / 内存上限）
    s.cpuLimitPercent = cfgInt(path, "settings.cpuLimitPercent", s.cpuLimitPercent);
    s.gpuLimitPercent = cfgInt(path, "settings.gpuLimitPercent", s.gpuLimitPercent);
    s.gpuPatternStream = cfgBool(path, "settings.gpuPatternStream", s.gpuPatternStream);
    s.bedrockSimulationDistance = cfgInt(path, "settings.bedrockSimulationDistance", s.bedrockSimulationDistance);
    s.ringCoarseStep = cfgInt(path, "settings.ringCoarseStep", s.ringCoarseStep);
    s.ringStatBands = cfgInt(path, "settings.ringStatBands", s.ringStatBands);
    s.rateUnit = std::clamp(cfgInt(path, "rateUnit", s.rateUnit), 0, 2);
    s.memLimitMB = cfgInt(path, "settings.memLimitMB", s.memLimitMB);
    s.allowHomogeneousResults = cfgBool(path, "settings.allowHomogeneousResults", s.allowHomogeneousResults);
    // v3.15.3：settings.autoCheckGpuAtStartup 已废弃 —— GPU 启用即启动时自动检测。
    // 旧配置里的该键仍可被解析（不报错），但不再影响行为；下次写盘会自然移除。
    (void)cfgBool(path, "settings.autoCheckGpuAtStartup", false);
    // v3.3.9（任务书 二）：资源控制
    s.cpuLimitPercent = cfgInt(path, "settings.cpuLimitPercent", s.cpuLimitPercent);
    s.memLimitMB = cfgInt(path, "settings.memLimitMB", s.memLimitMB);
    s.allowHomogeneousResults = cfgBool(path, "settings.allowHomogeneousResults", s.allowHomogeneousResults);
    s.updateReminderDays = cfgInt(path, "settings.updateReminderDays", s.updateReminderDays);
    m_settings = s;
    {
        const int uiVersion = cfgInt(path, "settings.uiVersion", 1);
        if (uiVersion < 2) {
            m_settings.defaultStopAtTarget = false;
            m_settings.cpuLimitPercent = 100;
            m_settings.gpuLimitPercent = 100;
            m_settings.gpuPatternStream = true;
        }
    }
    // v3.16.2.x: remove prescan caches from older app versions; legacy hash files too.
    {
        const QString root = s.cacheDir.isEmpty()
                                 ? QString::fromStdWString(appDirPath().wstring())
                                 : s.cacheDir;
        const int removed = slime::cleanupPrescanCache(root.toStdString(), kAppVersion);
        if (removed > 0)
            std::fprintf(stderr, "[环形] 已清理旧版本预筛缓存：%d 个\n", removed);
        if (m_prescanCachePanel) m_prescanCachePanel->setCacheRoot(root, QString::fromLatin1(kAppVersion));
    }
}

void MainWindow::applyAppSettings(const AppSettings& s)
{
    const AppSettings old = m_settings;
    m_settings = s;
    // 1) 立即生效：滚轮开关（下次事件即生效）、更新提醒天数、日志级别
    if (old.updateReminderDays != s.updateReminderDays) {
        initUpdateReminder();
    }
    // v3.4.11：日志模式改为**按设置幂等收敛**（原来只在设置值变化时才 setMode）——
    // 否则「命令/菜单把 LogBus 改了、但设置值没变」的情况下两边会漂移，
    // 界面（设置页、菜单勾选、日志面板）与实际写盘模式不一致。
    {
        const slime::LogMode want = !s.logAtStartup
                                        ? slime::LogMode::Off
                                        : (s.logLevel == 1 ? slime::LogMode::Detailed
                                                           : slime::LogMode::Brief);
        if (slime::LogBus::mode() != want) slime::LogBus::setMode(want);
        if (m_logPanel) m_logPanel->refreshFromBus();
        updateLogMenuText();
    }
    (void)old;
    // 2) 缓存目录：切换缓存文件位置（若已有缓存则迁移到新目录）
    if (old.cacheDir != s.cacheDir) {
        const std::filesystem::path base = s.cacheDir.isEmpty()
                                               ? appDirPath()
                                               : std::filesystem::path(s.cacheDir.toStdWString());
        const std::filesystem::path newFile = base / kCacheFileName;
        std::error_code ec;
        if (std::filesystem::exists(m_cacheFile, ec) && m_cacheFile != newFile) {
            std::filesystem::create_directories(base, ec);
            std::filesystem::copy_file(m_cacheFile, newFile, std::filesystem::copy_options::overwrite_existing, ec);
        }
        m_cacheFile = newFile;
        updateCacheStatusUi();
        addFeedback(2, slime::ui::tr(slime::ui::t("ui.6533e0806676")).arg(QString::fromStdWString(base.wstring())));
    }
    // v3.15.4（设置开关审计）：「启动时自动加载缓存」此前完全没接线。本次运行内重新打开 ⇒
    //   立即加载缓存索引；关闭只影响下次启动（不在运行中卸载已加载缓存，避免打断缓存搜索）。
    if (old.autoLoadCache != s.autoLoadCache) {
        if (s.autoLoadCache) {
            reloadV3CacheAfterImport();
        } else {
            Logger::info("设置「启动时自动加载缓存」已关闭：本次运行保持已加载缓存，下次启动生效");
        }
    }
    // v3.15.3（预算提示同步）：缓存容量上限同时驱动「缓存构建」页的预算输入与实时摘要。
    // 旧实现只在设置页更新 m_settings，构建页仍显示旧预算/旧摘要（用户反馈预算不同步）。
    if (m_w && m_w->bBudget && old.cacheMaxMB != s.cacheMaxMB) {
        QSignalBlocker block(m_w->bBudget);
        m_w->bBudget->setValue(std::clamp(s.cacheMaxMB, 64, 32768));
        updateBuildEstimateLive();
    }
    // 3) v3.3.6 新增项立即生效：主题、提示音、日志面板显示参数、调试模式
    // v3.4.11（用户拍板：全局约束）——**任何设置变更都不重放 QSS，除非主题真的变了**。
    //   旧实现每次 applyAppSettings 都重放整份样式表（Qt 要重新 polish 全部控件），
    //   于是任何滑块拖动都会卡（音量条只是最明显的暴露点）。
    //   主题下拉 / 主题命令走的是「档位真的不同」这条路，因此不会漏换肤。
    if (old.theme != s.theme ||
        slime::ThemeManager::instance().mode() != slime::ThemeManager::modeFromString(s.theme)) {
        applyThemeFromSettings();
    }
    // v3.6.6（用户要求）：有些设置必须重启才生效（日志目录/保留天数/窗口记忆）。
    //   开启「自动重启」时，检测到这类改动就直接重启程序，省得用户手动关掉再开。
    {
        const bool needRestart = (old.logSubDir != s.logSubDir) || (old.logKeepDays != s.logKeepDays) ||
                                 (old.rememberWindow != s.rememberWindow);
        m_restartPending = needRestart;
        if (needRestart && s.autoRestart && !m_uiQuiet) {
            addFeedback(2, slime::ui::tr(slime::ui::t("ui.077be65263b2")));
            QTimer::singleShot(300, this, [this]() { restartApplication(); });
        } else if (needRestart) {
            addFeedback(2, slime::ui::tr(slime::ui::t("ui.60e5b5c99c91")));
        }
    }
    (void)old;
    // v3.5.26（用户反馈「语言切换被错误回退」）：恢复**即时切换** —— 已迁移的文案立刻变，
    //   其余老文案提示重启后彻底生效（不再假装需要重启，避免用户以为设置没保存）。
    if (!m_uiQuiet && old.language != s.language) {   // v3.5.27：自检里不切语言，保证断言稳定
        const QString lang = s.language.trimmed().toLower();
        slime::ui::setLanguage(lang == QLatin1String("en") ? slime::ui::Language::English
                                                           : (lang == QLatin1String("zh-tw") || lang == QLatin1String("tw"))
                                                                 ? slime::ui::Language::Traditional
                                                                 : slime::ui::Language::Chinese);
        retranslateModeUi();
        applyLanguage();
        setStatus(slime::ui::tr(slime::ui::t("ui.1f9090fec01f")));
        std::fprintf(stderr, "[\u8bbe\u7f6e] \u754c\u9762\u8bed\u8a00\u6539\u4e3a %s\uff08\u91cd\u542f\u540e\u751f\u6548\uff09\n",
                     s.language.toUtf8().constData());
    }
    // 全屏方式改了 → 立即按新模式切换（不需要重启）
    if (old.fullscreenMode != s.fullscreenMode) applyFullscreenMode();
    slime::SoundPlayer::setEnabled(s.soundOnComplete);
    if (m_logPanel) {
        m_logPanel->setAutoScroll(s.logAutoScroll);
        m_logPanel->setMaxLines(s.logMaxLines);
    }
    // v3.3.7（P1-6）：崩溃转储开关真正生效（无需重启）
    // v3.4.11：改为无条件调用（幂等）——只在"变化时"调用会因外部状态漂移而漏配
    slime::CrashDump::setEnabled(s.crashDump);
    if (old.crashDump != s.crashDump) {
        slime::IncidentLog::note(std::string("崩溃转储已") + (s.crashDump ? "开启" : "关闭"));
        addFeedback(2, s.crashDump ? slime::ui::t("ui.ffaefd5b8195")
                                   : slime::ui::t("ui.e83c9f99b58b"));
    }
    slime::IncidentLog::setVerbose(s.debugMode);
    if (old.debugMode != s.debugMode) {
        slime::LogBus::info(std::string("调试模式 ") + (s.debugMode ? "已开启" : "已关闭"));
        addFeedback(2, s.debugMode ? slime::ui::t("ui.6cf4e0cdf166")
                                   : slime::ui::t("ui.551cb231385d"));
    }
    // ---- v3.5.23（用户反馈：大部分设置项无法立即生效）----
    //   搜索默认值以前只在启动时套用一次。现在改成「立刻套用，但只覆盖仍是旧默认值的控件」，
    //   这样既立即生效，又不会抹掉用户在当前搜索页手改的值。
    {
        QStringList applied;
        // v3.5.26（用户反馈「选项切换仍然无法立即生效」）：设置页是显式操作 —— 改了就套用到当前搜索页，
        //   不再要求「控件还停在旧默认值」（那个启发式在用户手动改过搜索页后会静默不生效）。
        auto anyWidget = [](QWidget*) { return true; };
        if (old.defaultThreads != s.defaultThreads ) {
            m_w->threads->setValue(s.defaultThreads > 0 ? s.defaultThreads : 0);
            applied << slime::ui::t("ui.1795484c760a");
        }
        if (old.defaultTargetCount != s.defaultTargetCount ) {
            m_w->targetCount->setValue(s.defaultTargetCount > 0 ? s.defaultTargetCount : 1);
            applied << slime::ui::t("ui.41162519d223");
        }
        if (old.defaultStopAtTarget != s.defaultStopAtTarget &&
            true) {
            m_w->stopAtTarget->setChecked(s.defaultStopAtTarget);
            applied << slime::ui::t("ui.787ef54c30cd");
        }
        // v3.15.x（P1）：同质化开关已前移到搜索页；设置页改动仍作为“默认值”同步过去。
        if (old.allowHomogeneousResults != s.allowHomogeneousResults && m_w->allowHomogeneous) {
            QSignalBlocker block(m_w->allowHomogeneous);
            m_w->allowHomogeneous->setChecked(s.allowHomogeneousResults);
            applied << slime::ui::t("ui.allow_homogeneous_label");
        }
        if (old.defaultPreset != s.defaultPreset && s.defaultPreset != QLatin1String("none")) {
            const QString pv = s.defaultPreset;
            if (pv == QLatin1String("near")) applyPreset(20000);
            else if (pv == QLatin1String("local")) applyPreset(200000);
            else if (pv == QLatin1String("global")) applyPreset(1000000);
            applied << slime::ui::t("ui.427110e95874");
        }
        if (old.defaultGpu != s.defaultGpu && m_w->gpuCheck) {
            m_w->gpuCheck->setChecked(s.defaultGpu);
            applied << slime::ui::t("ui.18b6202383c3");
        }
        if (!applied.isEmpty())
            addFeedback(2, slime::ui::tr(slime::ui::t("ui.525a0adce0d1")).arg(applied.join(QStringLiteral("、"))));
    }

    // v3.10.9：设置页改动同步到搜索页「GPU 设置」展开面板
    if (m_w) {
        if (m_w->gpuStreamCheck) {
            QSignalBlocker b(m_w->gpuStreamCheck);
            m_w->gpuStreamCheck->setChecked(s.gpuPatternStream);
        }
        if (m_w->gpuLimitSpin) {
            QSignalBlocker b(m_w->gpuLimitSpin);
            m_w->gpuLimitSpin->setValue(std::clamp(s.gpuLimitPercent, 10, 100));
        }
        // v3.15.3：gpuAutoCheck 已删除（GPU 启用即启动时自动检测），不再有 UI 同步。
    }
    // v3.15.4（GPU 次级开关审计）：图案流式/占用率上限改动后立即写进引擎环境变量，
    //   下一次搜索即生效（旧实现只在整图估算路径写，普通搜索永远用旧值/默认值）。
    applyGpuRuntimeTuningEnv();
    // 4) 其它项在下次搜索/启动时生效（默认值语义）：**合并写入** config.json
    //    v3.4.11（用户拍板）：这里是「设置改动 → 落盘」的唯一出口；拖动滑块时每 60ms 都同步写整份
    //    文件会卡，因此登记待写、空闲 500ms 或滑块释放时再落盘（flushPendingConfigWrite）。
    scheduleConfigWrite();
    // v3.4.11：程序化改设置（命令 / 恢复默认 / 读配置）后立刻把真实状态收敛到设置页。
    // 否则挂起的「设置自动生效」定时器 60ms 后会用**过期页面值**把刚改的设置改回去
    //（自检实测：主题被改回并多出一次 QSS 重放）。
    syncSettingsPageFromState();
    updateMemoryBudgetUi();   // v3.16.x：内存上限变化后刷新搜索页 ④ 执行设置摘要
    syncRingRadiusFromSettings();   // v3.16.x：环形半径设置变化后同步搜索页 ③ 结果要求的环形选项控件
    addFeedback(2, slime::ui::tr(slime::ui::t("ui.c68f92da9c8f")));
    setStatus(slime::ui::tr(slime::ui::t("ui.c5c0ada6fbc6")));
    slime::LogBus::info("程序设置已应用");
}

// v3.15.x（搜索页 ④ 执行设置）：RAM 预算摘要 —— 与 runSearch 完全同源（MemoryBudget::fromSettingMB），
//   只读展示「自动/手动 + 分块位图 / pack LRU / GPU 主机」三档；上限仍在设置页调整。
void MainWindow::updateMemoryBudgetUi()
{
    if (!m_w || !m_w->memoryBudgetLabel) return;
    const slime::MemoryBudget b = slime::MemoryBudget::fromSettingMB(m_settings.memLimitMB);
    const auto mb = [](int64_t bytes) { return bytes / (1024 * 1024); };
    const QString mode = b.automatic
                             ? slime::ui::t("ui.4afad877551a")
                             : slime::ui::t("ui.memory_budget_manual").arg(m_settings.memLimitMB);
    QString text = slime::ui::t("ui.memory_budget_summary")
                       .arg(mode)
                       .arg(mb(b.chunkBitmapBytes))
                       .arg(mb(b.packCacheBytes))
                       .arg(mb(b.gpuHostBytes));
    if (b.clamped) text += slime::ui::t("ui.memory_budget_clamped");
    m_w->memoryBudgetLabel->setText(text);
    if (m_w->memoryBudgetLabel->toolTip().isEmpty())
        m_w->memoryBudgetLabel->setToolTip(slime::ui::t("ui.memory_budget_tip"));
}

// v3.14.1（环形双平台隔离）：仅同步 Bedrock 模拟距离；内/外半径不再可配。
void MainWindow::syncRingRadiusFromSettings()
{
    if (!m_w || !m_w->simDistance) return;
    QSignalBlocker b(m_w->simDistance);
    m_w->simDistance->setValue(std::clamp(m_settings.bedrockSimulationDistance, 4, 12));
    updateSimDistanceNote();
}

void MainWindow::showProgramSettings()
{
    // v3.3.6：自检模式只记录「入口被点击」，不弹模态对话框（自动化流程不能被阻塞）
    m_settingsDialogOpened = true;
    if (m_uiQuiet) {
        setStatus(slime::ui::tr(slime::ui::t("ui.94db9de1ffcf")));
        return;
    }
    SettingsDialog dlg(m_settings, this);
    dlg.setValues(m_settings);
    dlg.exec();
    const bool openLogDir = dlg.openLogDirRequested();
    const bool clearCache = dlg.clearCacheRequested();
    if (!dlg.applied()) {
        setStatus(slime::ui::tr(slime::ui::t("ui.d75c517a8e4a")));
        return;
    }
    const AppSettings s = dlg.settings();
    applyAppSettings(s);
    if (openLogDir) {
        const auto dir = appDirPath() / (s.logSubDir.isEmpty() ? "logs" : s.logSubDir.toStdString());
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        QDesktopServices::openUrl(QUrl::fromLocalFile(QString::fromStdWString(dir.wstring())));
    }
    if (clearCache) {
        m_cache->clear();
        std::error_code ec;
        std::filesystem::remove(m_cacheFile, ec);
        std::filesystem::remove(appDirPath() / kCacheLegacyFileName, ec);
        updateCacheStatusUi();
        addFeedback(2, slime::ui::tr(slime::ui::t("ui.71e8b41e4d10")));
    }
    // 清空缓存请求的访问器（在对话框销毁前读取，避免悬垂）
}

// 读取 build_date.txt（与 exe 同目录，ISO 日期）；缺失/非法时回退编译期默认日期，
// 计算距离今天的天数：> 30 天则在工具栏显示更新提醒徽章（点击打开下载页）。
void MainWindow::initUpdateReminder()
{
    const QString defDate = QStringLiteral("2026-09-20"); // 编译期默认（打包脚本会写入真实日期）
    QString dateText = defDate;
    const auto path = appDirPath() / "build_date.txt";
    std::ifstream in(path);
    if (in) {
        std::string line;
        std::getline(in, line);
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ')) line.pop_back();
        if (!line.empty()) {
            const QDate d = QDate::fromString(QString::fromStdString(line).trimmed(), Qt::ISODate);
            if (d.isValid()) {
                dateText = d.toString(Qt::ISODate);
            } else {
                slime::LogBus::warning("build_date.txt 格式非法（应为 ISO 日期，如 2026-09-20），使用默认日期");
            }
        }
    }
    const QDate rel = QDate::fromString(dateText, Qt::ISODate);
    if (!rel.isValid()) {
        slime::LogBus::warning("发布日期无效，跳过更新提醒");
        return;
    }
    m_daysSinceRelease = static_cast<int>(rel.daysTo(QDate::currentDate()));
    if (m_daysSinceRelease > 30) {
        m_updateBadgeVisible = true;
        m_updateBadge->setText(slime::ui::t("ui.30476aaf4b92").arg(m_daysSinceRelease));
        m_updateBadge->setToolTip(slime::ui::t("ui.f953ab12b923").arg(releasePageUrl()));
        m_updateBadge->setVisible(true);
        addFeedback(2, slime::ui::tr(slime::ui::t("ui.d5c607c89b26"))
                           .arg(m_daysSinceRelease)
                           .arg(dateText));
    } else {
        m_updateBadgeVisible = false;
        m_updateBadge->setVisible(false);
    }
    slime::LogBus::info("发布日期 " + dateText.toStdString() + "，已发布 " +
                        std::to_string(m_daysSinceRelease) + " 天" +
                        (m_updateBadgeVisible ? "（显示更新提醒徽章）" : ""));
}

namespace {
// v3.15.x（冒牌程序防护）：计算当前可执行文件的 SHA256，供「关于」页与官方发布页指纹对照。
QString executableSha256()
{
    QFile f(QCoreApplication::applicationFilePath());
    if (!f.open(QIODevice::ReadOnly)) return QStringLiteral("<unavailable>");
    QCryptographicHash h(QCryptographicHash::Sha256);
    if (!h.addData(&f)) return QStringLiteral("<unavailable>");
    return QString::fromLatin1(h.result().toHex());
}
} // namespace

void MainWindow::showAboutDialog()
{
    // v3.7.5：与「联系我们」做差异化 —— 这里只讲「这是什么、怎么算的、什么版本」；
    //   反馈渠道统一放到「联系我们」，避免两处文案几乎一样。
    const bool en = slime::ui::isEnglish();
    const QString text =
        en ? QStringLiteral(
                 "SlimeFinder — the most compatible cross-vendor slime finder\n\n"
                 "Java / Bedrock slime chunk search + AFK farm planning\n\n"
                 "• One installer covers AMD / Intel / NVIDIA OpenCL and CPU fallback\n"
                 "• No CUDA dependency; GPU/CPU results match bit-for-bit\n"
                 "• NVIDIA CUDA-specialized tools may still be faster on some raw full-world scans;\n"
                 "  SlimeFinder prioritizes cross-vendor availability and keeps closing the gap\n\n"
                 "Version: %1\nBuild date file: build_date.txt\nReleased: %2 days ago\n\n"
                 "Slime chunks are derived from the world seed with the same arithmetic as the game "
                 "(Java 48-bit LCG; Bedrock MT19937), verified bit-for-bit against the reference "
                 "implementation. The Bedrock algorithm was reverse-engineered by @protolambda / @jocopa3.\n\n"
                 "Runs offline by default. Optional anonymous usage statistics are OFF unless you enable them in Help -> Anonymous statistics.\n"
                 "For feedback channels see Help -> Contact; for credits see Help -> Credits.\n\n"
                 "Download page: %3")
                 .arg(QLatin1String(kAppVersion))
                 .arg(m_daysSinceRelease)
                 .arg(releasePageUrl()) +
            QStringLiteral("\n\n") + slime::ui::t("ui.build_fingerprint").arg(executableSha256())
             : slime::ui::t("ui.833b150c8f74")
                 .arg(QLatin1String(kAppVersion))
                 .arg(m_daysSinceRelease)
                 .arg(releasePageUrl()) +
            QStringLiteral("\n\n") + slime::ui::t("ui.build_fingerprint").arg(executableSha256());
    addFeedback(2, slime::ui::tr(slime::ui::t("ui.07efca1cd67e")));
    if (!m_uiQuiet) {
        QMessageBox box(this);
        box.setWindowTitle(slime::ui::t("ui.bed172efc953"));
        box.setTextFormat(Qt::PlainText);
        box.setText(text);
        box.setStandardButtons(QMessageBox::Ok);
        box.exec();
    }
}


void MainWindow::resetLayout()
{
    if (m_hSplit) m_hSplit->setSizes(QList<int>() << 380 << 480 << 360);   // v3.10.0：三纵列
    if (m_rightSplit) m_rightSplit->setSizes(QList<int>() << 560 << 240);   // v3.10.1：结果 / 过程
    selectBottomCategory(0); // v3.3.6：恢复默认布局回到「进度」分类
    resize(1280, 860);
    setStatus(slime::ui::tr(slime::ui::t("ui.9e6824a751ec")));
    addFeedback(2, slime::ui::tr(slime::ui::t("ui.cab9d4b12553")));
}

// ============================================================================
// v3.3.4（任务书 2.3）：启用日志（隐蔽入口 + 两级选项）
// ============================================================================
void MainWindow::showEnableLogDialog()
{
    slime::LogMode mode = slime::LogBus::mode();
    if (mode == slime::LogMode::Off) mode = slime::LogMode::Brief;
    if (!::showEnableLogDialog(this, &mode)) return; // 用户取消
    slime::LogBus::setMode(mode);
    saveUiStateToConfig(); // 写回 config.json（含 log.mode）
    if (m_logPanel) m_logPanel->refreshFromBus();
    const QString name = QString::fromUtf8(slime::LogBus::modeName(mode));
    addFeedback(3, slime::ui::tr(slime::ui::t("ui.b1533230c471")).arg(name));
    setStatus(slime::ui::tr(slime::ui::t("ui.b85b877657d1")).arg(name));
    slime::LogBus::info("日志模式切换为 " + std::string(slime::LogBus::modeName(mode)));
}

// ============================================================================
// v3.3.4（任务书 7）：UI 截图验证 —— 规定尺寸 / splitter 极限位置 / 四个标签页 / 每个菜单展开
// 由 GUI 自检在 SLIME_SHOT 设置时调用；每张截图前都做布局校验（无横向滚动条）。
// ============================================================================
#include "MainWindowScreenshots.inc"

void MainWindow::adjustMapSquare()
{
    // v3.6.6（用户反馈「每点一次按钮到处跑」）：用户手动拖过分隔条后程序不再抢着改尺寸
    if (m_rightSplitUserMoved) return;
    if (!m_rightSplit || !m_mapPanel) return;
    static bool adjusting = false;
    if (adjusting) return;
    const int totalH = m_rightSplit->height();
    const int totalW = m_rightSplit->width();
    if (totalH < 160 || totalW < 160) return;
    adjusting = true;
    const bool resultVisible = m_w && m_w->resultTable && m_w->resultTable->isVisible();
    const int chrome = 2 * 32;                 // 两个标题行
    const int squareH = (std::min)(totalW - 4, totalH - chrome);
    int mapH = resultVisible ? (std::max)((std::min)(squareH, totalH * 6 / 10), 200)
                             : (std::max)(squareH, 200);
    mapH = (std::min)(mapH, totalH - chrome);
    const int rest = (std::max)(60, totalH - chrome - mapH);
    const QList<int> want = QList<int>() << mapH << rest;
    if (m_rightSplit->sizes() != want) m_rightSplit->setSizes(want);
    adjusting = false;
}

// v3.5.5：结果列表面板折叠
void MainWindow::toggleResultPane()
{
    if (!m_resultPane || !m_w || !m_w->resultTable) return;
    const bool show = !m_w->resultTable->isVisible();
    m_w->resultTable->setVisible(show);
    if (m_resultSpacer) m_resultSpacer->setVisible(!show);
    if (m_resultToggle) m_resultToggle->setArrowType(show ? Qt::DownArrow : Qt::RightArrow);
    m_rightSplitUserMoved = false;
    setStatus(show ? slime::ui::t("ui.7b68fe95d4a2") : slime::ui::t("ui.afdc9c7d9b9b"));
    // v3.6.9：折叠/展开期间把分隔条尺寸钉住，标题行（按钮）原地不动
    {
        const QList<int> keep = m_rightSplit->sizes();
        auto pin = [this, keep]() {
            if (keep.size() >= 2) m_rightSplit->setSizes(keep);
        };
        pin();
        QTimer::singleShot(0, this, pin);
    }

}

namespace {
// v3.15.x（UX-3）：结果列表「建议挂机坐标」列 —— X/Y/Z 合并到一格；
//   排序按数值 (x, y, z) 而不是文本字面序；Y 缺失（>64 候选/非环形）时退回 (x, z)。
class ResultCoordItem : public QTableWidgetItem {
public:
    explicit ResultCoordItem(const QString& text) : QTableWidgetItem(text) {}
    bool operator<(const QTableWidgetItem& other) const override
    {
        const auto* o = dynamic_cast<const ResultCoordItem*>(&other);
        if (!o) return QTableWidgetItem::operator<(other);
        if (x != o->x) return x < o->x;
        if (y != o->y) return y < o->y;
        return z < o->z;
    }
    int x = 0;
    int y = 0;
    int z = 0;
    bool hasY = false;
};

// v3.15.x：结果表「有效格 · 总权重」列 —— 显示是格式化文本，排序必须按数值
//   （此前是纯文本 item，点击表头会按字符串排序，用户报告“按有效格数量排序有问题”）。
class ResultQualityItem : public QTableWidgetItem {
public:
    explicit ResultQualityItem(qlonglong blocks, double weight) : m_blocks(blocks), m_weight(weight) {}
    bool operator<(const QTableWidgetItem& other) const override
    {
        const auto* o = dynamic_cast<const ResultQualityItem*>(&other);
        if (!o) return QTableWidgetItem::operator<(other);
        if (m_blocks != o->m_blocks) return m_blocks < o->m_blocks;
        return m_weight < o->m_weight;
    }
    qlonglong blocks() const noexcept { return m_blocks; }

private:
    qlonglong m_blocks = 0;
    double m_weight = 0.0;
};
} // namespace

// v3.5.5：结果灌进列表（排名/建议挂机坐标 X/Y/Z/距离/密度或覆盖/跳转按钮）；表头点击可排序
// v3.15.x（UX-3）：X、Z 两列合并为「建议挂机坐标」一列；环形结果显示高度模型精修后的
//   (x, y, z)（y = 基岩层 + H），非环形窗口结果显示窗口中心 (x, z)。
// v3.14.1：点击结果行统一入口（替代已移除的「跳转」按钮列）。
void MainWindow::activateResultRow(int row)
{
    if (!m_w || !m_w->resultTable || row < 0) return;
    auto* table = m_w->resultTable;
    const auto* idxItem = table->item(row, 0);
    const int original = idxItem ? idxItem->data(Qt::UserRole).toInt() : -1;
    if (original < 0) return;
    m_activeResultOriginal = original;
    applyResultRowHighlight();
    if (!m_lastAfk.empty() && original < static_cast<int>(m_lastAfk.size())) {
        focusAfkCandidate(original);
        return;
    }
    const auto* coord = table->item(row, 3);
    if (m_map) m_map->setFocusedResult(original);
    if (!coord) return;
    const int bx = coord->data(Qt::UserRole + 1).toInt();
    const int bz = coord->data(Qt::UserRole + 3).toInt();
    focusMapOnChunk(bx >= 0 ? bx >> 4 : -((-bx + 15) >> 4), bz >= 0 ? bz >> 4 : -((-bz + 15) >> 4));
}

// v3.14.1：最近跳转的结果行常绿显示，便于辨认「刚才/当前眼前」的结果。
// v3.15.x（UI 修复）：高亮行不再写 item 的 Background/Foreground 角色 ——
//   全局 QSS 的 `QTableWidget::item` 规则会吞掉 BackgroundRole，浅色模式下白字落白底
//   （用户实测「点击结果后文字变白且无法恢复」）。改为用标记角色 + 结果列表委托绘制绿底白字，
//   普通行保持主题默认颜色；取消高亮 / 换一批结果时颜色立即恢复正常。
void MainWindow::applyResultRowHighlight()
{
    if (!m_w || !m_w->resultTable) return;
    auto* table = m_w->resultTable;
    for (int r = 0; r < table->rowCount(); ++r) {
        const auto* idx = table->item(r, 0);
        const int original = idx ? idx->data(Qt::UserRole).toInt() : -1;
        const bool active = original >= 0 && original == m_activeResultOriginal;
        for (int c = 0; c < table->columnCount(); ++c) {
            if (auto* item = table->item(r, c)) {
                // 清掉旧实现可能残留的高亮角色（否则主题 QSS 下会留下白字）。
                item->setData(Qt::BackgroundRole, QVariant());
                item->setData(Qt::ForegroundRole, QVariant());
                item->setData(kResultActiveRowRole, active);
            }
            if (QWidget* w = table->cellWidget(r, c)) {
                w->setStyleSheet(active ? QStringLiteral("background:#2E7D32;color:#FFFFFF;") : QString());
            }
        }
    }
    table->viewport()->update();
}

void MainWindow::fillResultTable()
{
    if (!m_w || !m_w->resultTable) return;
    auto* t = m_w->resultTable;
    const bool wasSorting = t->isSortingEnabled();
    t->setSortingEnabled(false);
    t->setRowCount(0);
    const auto& results = m_lastOutcome.results;
    const int shown = static_cast<int>((std::min)(results.size(), static_cast<size_t>(kResultDisplayCap)));
    t->setRowCount(shown);
    // v3.15.x（UI 修复）：换一批结果后，旧的「最近跳转行」序号可能越界 —— 复位，
    //   否则新结果里会有一行莫名其妙被高亮（颜色看起来「恢复不了」的另一个来源）。
    if (m_activeResultOriginal >= shown) m_activeResultOriginal = -1;
    const bool ring = !m_lastAfk.empty();
    t->setColumnHidden(1, !ring);   // 折算面积（仅环形）
    // v3.15.0：正方形密度列已随密度引擎删除；仅环形模式第 3 列显示「覆盖率」。
    t->setColumnHidden(2, !ring);   // 覆盖率（仅环形）
    // v3.15.x：表头随模式切换（环形 = 建议挂机坐标 / 折算面积；其它 = 窗口坐标）。
    if (QTableWidgetItem* hdr = t->horizontalHeaderItem(3)) {
        hdr->setText(ring ? slime::ui::t("ui.result_afk_coord_header")
                          : slime::ui::t("ui.result_coord_header"));
        hdr->setToolTip(slime::ui::t("ui.result_afk_coord_tip"));
    }
    const bool bedrockLayered = ring && !m_lastAfk.empty() && m_lastAfk.front().bedrockLayered;
    if (QTableWidgetItem* hdr = t->horizontalHeaderItem(1)) {
        hdr->setText(bedrockLayered ? slime::ui::t("ui.result_bedrock_area_header")
                                    : slime::ui::t("ui.result_area_header"));
        hdr->setToolTip(bedrockLayered ? slime::ui::t("ui.result_bedrock_area_tip")
                                             .arg(QStringLiteral("—"))
                                             .arg(QStringLiteral("—"))
                                             .arg(QStringLiteral("—"))
                                             .arg(QStringLiteral("—"))
                                             .arg(QStringLiteral("—"))
                                       : slime::ui::t("ui.result_area_tip"));
    }
    // v3.10.3（用户要求）：极窄结果列的自适应 —— 按视口宽度隐藏次要列、
    //   列宽仍可由用户拖动；视口比内容更窄时出现横向滚动条。
    // v3.15.x（UI 优化）：列宽不再写死，灌完数据后按实际文本宽度重算（见函数末尾）。
    {
        const int vw = t->viewport() ? t->viewport()->width() : 0;
        t->setColumnHidden(4, vw > 0 && vw < 260);   // 极窄窗口先折叠距离
        t->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        t->horizontalHeader()->setMinimumSectionSize(36);
        t->horizontalHeader()->setStretchLastSection(false);
    }
    for (int i = 0; i < shown; ++i) {
        const auto& r = results[static_cast<size_t>(i)];
        int blockX = (r.minX + r.maxX + 1) * 8;
        int blockZ = (r.minZ + r.maxZ + 1) * 8;
        int blockY = 0;
        bool hasY = false;
        double value = 0.0;
        const slime::AfkCandidate* afk = nullptr;
        if (ring && i < static_cast<int>(m_lastAfk.size())) {
            afk = &m_lastAfk[static_cast<size_t>(i)];
            blockX = afk->x;
            blockZ = afk->z;
            value = afk->coveragePercent;
            if (afk->hasHeight) {
                hasY = true;
                blockY = afk->afkBaseY + afk->bestHeight;
            }
        }
        const double dist = std::hypot(static_cast<double>(blockX >> 4) - m_lastInfo.startX,
                                       static_cast<double>(blockZ >> 4) - m_lastInfo.startZ);
        auto* it0 = new QTableWidgetItem();
        it0->setData(Qt::DisplayRole, i + 1);
        it0->setData(Qt::UserRole, i);
        auto* itCoord = new ResultCoordItem(hasY ? QStringLiteral("%1 / %2 / %3").arg(blockX).arg(blockY).arg(blockZ)
                                                 : QStringLiteral("%1 / %2").arg(blockX).arg(blockZ));
        itCoord->x = blockX;
        itCoord->y = hasY ? blockY : 0;
        itCoord->z = blockZ;
        itCoord->hasY = hasY;
        itCoord->setData(Qt::UserRole + 1, blockX);
        itCoord->setData(Qt::UserRole + 2, hasY ? blockY : 0);
        itCoord->setData(Qt::UserRole + 3, blockZ);
        itCoord->setData(Qt::UserRole + 4, hasY);
        itCoord->setToolTip(slime::ui::t("ui.result_afk_coord_tip"));
        auto* itCoverage = new QTableWidgetItem();
        itCoverage->setData(Qt::DisplayRole, value);
        auto* itDistance = new QTableWidgetItem();
        itDistance->setData(Qt::DisplayRole, dist);
        t->setItem(i, 0, it0);
        t->setItem(i, 3, itCoord);
        t->setItem(i, 2, itCoverage);
        t->setItem(i, 4, itDistance);
        if (afk != nullptr) {
            // v3.15.x（社区口径）：环形结果第 4 列显示“折算面积” = **固定高度 2D 环带加权**
            //   （社区工具同口径）。高度精修只用于建议挂机 Y/参考面积，不参与质量排序。
            const qlonglong areaValue = afk->hasHeight
                                            ? static_cast<qlonglong>(std::llround(afk->coveredWeight))
                                            : static_cast<qlonglong>(afk->coveredBlocks);
            auto* it4 = new ResultQualityItem(areaValue, static_cast<double>(afk->coveredBlocks));
            it4->setText(QString::number(areaValue));
            if (afk->bedrockLayered) {
                it4->setToolTip(slime::ui::t("ui.result_bedrock_area_tip")
                                    .arg(afk->farmAverageEfficiency, 0, 'f', 0)
                                    .arg(afk->farmLayers)
                                    .arg(afk->farmValidLayers)
                                    .arg(afk->farmActiveLayers)
                                    .arg(afk->farmSulfurLayers));
            } else
            it4->setToolTip(afk->hasHeight
                                ? slime::ui::t("ui.result_area_detail")
                                      .arg(areaValue)
                                      .arg(afk->bestHeight)
                                      .arg(static_cast<qlonglong>(std::llround(afk->effectiveArea)))
                                      .arg(static_cast<qlonglong>(afk->heightBlocks))
                                : slime::ui::t("ui.aca2c2cb22cf")
                                      .arg(static_cast<qlonglong>(afk->coveredBlocks))
                                      .arg(afk->coveredWeight, 0, 'f', 0));
            it4->setData(Qt::UserRole + 1, areaValue);
            t->setItem(i, 1, it4);
        }
        // v3.14.1：移除「定位/跳转」按钮列，点击行即可跳转。
        auto* copyTp = new QPushButton(slime::ui::t("ui.copy_tp_command"), t);
        copyTp->setAutoDefault(false);
        copyTp->setObjectName(QStringLiteral("copyTpButton"));
        copyTp->setToolTip(slime::ui::t("ui.tp_copied").arg(QStringLiteral("/tp @s <x> <y> <z>")));
        connect(copyTp, &QPushButton::clicked, this, [this, copyTp]() {
            auto* table = m_w ? m_w->resultTable : nullptr;
            if (!table) return;
            int row = -1;
            for (int rr = 0; rr < table->rowCount(); ++rr) {
                if (table->cellWidget(rr, 5) == copyTp) { row = rr; break; }
            }
            if (row < 0) return;
            const auto* coord = table->item(row, 3);
            if (!coord) return;
            const int bx = coord->data(Qt::UserRole + 1).toInt();
            const int bz = coord->data(Qt::UserRole + 3).toInt();
            const bool hasY = coord->data(Qt::UserRole + 4).toBool();
            const int by = hasY ? coord->data(Qt::UserRole + 2).toInt() : 64;
            const QString cmd = QStringLiteral("/tp @s %1 %2 %3").arg(bx).arg(by).arg(bz);
            QApplication::clipboard()->setText(cmd);
            setStatus(slime::ui::tr(slime::ui::t("ui.tp_copied")).arg(cmd));
        });
        t->setCellWidget(i, 5, copyTp);
    }
    // v3.15.x（UI 优化）：按实际数据重算列宽 —— 紧凑且不截断；右侧多余宽度优先给
    //   「建议挂机坐标」这一关键列（避免固定列宽在宽窗口下留出大片空白）。
    {
        const int vw = t->viewport() ? t->viewport()->width() : 0;
        const QFontMetrics fm(t->font());
        const QFontMetrics hfm(t->horizontalHeader()->font());
        int widths[6] = { 0, 0, 0, 0, 0, 0 };
        for (int c = 0; c < t->columnCount(); ++c) {
            if (t->isColumnHidden(c)) continue;
            int w = 40;
            if (const QTableWidgetItem* hdr = t->horizontalHeaderItem(c))
                w = hfm.horizontalAdvance(hdr->text()) + 22;   // 表头 + 排序指示箭头留白
            if (c == 5) {
                for (int r = 0; r < (std::min)(t->rowCount(), 1); ++r) {
                    if (QWidget* cw = t->cellWidget(r, c))
                        w = (std::max)(w, cw->sizeHint().width() + 8);
                }
            } else {
                for (int r = 0; r < t->rowCount(); ++r) {
                    const QTableWidgetItem* it = t->item(r, c);
                    if (!it) continue;
                    // 数值列按委托的 1 位小数显示宽度计算，避免「9.2」被「9.2195…」撑宽。
                    const QString text = (c == 1 || c == 2 || c == 4)
                                             ? QString::number(it->data(Qt::DisplayRole).toDouble(), 'f', 1)
                                             : it->data(Qt::DisplayRole).toString();
                    w = (std::max)(w, fm.horizontalAdvance(text) + 16);
                }
            }
            widths[c] = w;
        }
        static const int kMinW[6] = { 36, 64, 48, 96, 48, 56 };
        static const int kMaxW[6] = { 64, 160, 110, 260, 110, 120 };
        int total = 0;
        for (int c = 0; c < t->columnCount(); ++c) {
            if (t->isColumnHidden(c)) continue;
            widths[c] = std::clamp(widths[c], kMinW[c], kMaxW[c]);
            total += widths[c];
        }
        if (vw > total && !t->isColumnHidden(1)) {
            // 最多吸收 160px，剩余空间留在表尾，保持数据列紧凑。
            widths[3] += (std::min)(vw - total, 160);
        }
        for (int c = 0; c < t->columnCount(); ++c) {
            if (t->isColumnHidden(c)) continue;
            t->setColumnWidth(c, widths[c]);
        }
    }
    if (m_resultCountLabel) {
        m_resultCountLabel->setText(shown > 0 ? slime::ui::t("ui.1389cca29639")
                                                   .arg(results.size())
                                                   .arg(shown < static_cast<int>(results.size())
                                                            ? slime::ui::t("ui.7d5266ad5822").arg(shown)
                                                            : QString())
                                            : slime::ui::t("ui.a535edb5149b"));
    }
    applyResultRowHighlight();
    t->setSortingEnabled(wasSorting);
}

// v3.9.12：结果要求冲突裁决 —— 忽略阈值（最优候选）时阈值/早停/智能范围无效；
//   图案模式下阈值与忽略阈值都无效。只改可用性，不改值与结果语义。
void MainWindow::applyResultConflicts()
{
    if (!m_w) return;
    // v3.15.0：方形密度的「忽略阈值（最优候选）」开关已删除；
    // 最小覆盖率现在是农场搜索的环带覆盖率下限，图案搜索下不可用。
    const bool patternMode = m_w->strictRadio && m_w->strictRadio->isChecked();
    if (m_w->minCoverage) m_w->minCoverage->setEnabled(!patternMode);
}

// ===================== v3.9.11：结果要求方案（预设） =====================
//   原则：方案只控制**会改变结果**的开关；GPU/线程/缓存等加速项永不参与。
namespace {
struct PresetDef {
    const char* label;
    const char* hint;
    bool stop;
    bool smart;
    int homogeneous; // -1=跟随设置，0=关闭，1=允许
    int lockDir;     // -1=不改，0=四方向，1=锁定
    int target;      // <=0=不改
    // v3.15.x：最小覆盖率也是“结果要求”的一部分 —— 方案切换要一起恢复，
    //   否则用户改过最小覆盖率后选其它方案，提示消失了值却没变（用户反馈）。
    double minCoverage; // <0 = 不改；农场方案 = 0.3（默认），环形方案 = 0.0
};
const PresetDef kPresetFarm[] = {
    { "ui.preset.quick_nearest", "ui.preset.hint_quick", true, false, 1, -1, -1, 0.3 },
    { "ui.preset.all", "ui.preset.hint_all", false, false, 1, -1, -1, 0.3 },
    { "ui.preset.distinct_stop", "ui.preset.hint_distinct_stop", true, false, 0, -1, -1, 0.3 },
    { "ui.preset.distinct_all", "ui.preset.hint_distinct_all", false, false, 0, -1, -1, 0.3 },
    { "ui.preset.exact_nearest", "ui.preset.hint_exact", false, false, 1, -1, -1, 0.3 },
    { "ui.preset.speed_truncate", "ui.preset.hint_speed", true, false, 0, -1, -1, 0.3 },
    { "ui.preset.coarse", "ui.preset.hint_coarse", true, false, 1, -1, -1, 0.3 },
};
const PresetDef kPresetPattern[] = {
    { "ui.preset.pattern_single", "ui.preset.hint_pattern_single", true, false, -1, 1, -1, -1.0 },
    { "ui.preset.pattern_four", "ui.preset.hint_pattern_four", true, false, -1, 0, -1, -1.0 },
    { "ui.preset.pattern_all", "ui.preset.hint_pattern_all", false, false, -1, -1, -1, -1.0 },
};
const PresetDef kPresetRing[] = {
    { "ui.preset.auto_density", "ui.preset.hint_auto_density", false, false, 0, -1, -1, 0.0 },
    { "ui.preset.ring_max", "ui.preset.hint_ring_max", false, false, 1, -1, -1, 0.0 },
    { "ui.preset.ring_distinct", "ui.preset.hint_ring_distinct", false, false, 0, -1, -1, 0.0 },
};
} // namespace

void MainWindow::rebuildPresets()
{
    if (!m_w || !m_w->presetCombo) return;
    const bool pattern = m_w->strictRadio && m_w->strictRadio->isChecked();
    const bool ringShape = !pattern && m_w->shapeRingRadio && m_w->shapeRingRadio->isChecked();
    m_presetPatternMode = pattern ? 1 : 0;
    m_presetApplying = true;
    m_w->presetCombo->clear();
    if (pattern) {
        for (const auto& pd : kPresetPattern) m_w->presetCombo->addItem(slime::ui::t(pd.label));
    } else if (ringShape) {
        for (const auto& pd : kPresetRing) m_w->presetCombo->addItem(slime::ui::t(pd.label));
    } else {
        for (const auto& pd : kPresetFarm) m_w->presetCombo->addItem(slime::ui::t(pd.label));
    }
    m_w->presetCombo->addItem(slime::ui::t("ui.c493338e8c33"));
    m_w->presetCombo->setCurrentIndex(0);
    m_presetApplying = false;
    applySelectedPreset();
}

void MainWindow::applySelectedPreset()
{
    if (!m_w || !m_w->presetCombo) return;
    const bool pattern = (m_presetPatternMode == 1);
    const bool ringShape = !pattern && m_w->shapeRingRadio && m_w->shapeRingRadio->isChecked();
    const int customIdx = pattern ? 3 : (ringShape ? 3 : 7);
    const int idx = m_w->presetCombo->currentIndex();
    if (idx < 0 || idx > customIdx) return;
    m_presetLastIndex = idx;

    if (idx == customIdx) {
        if (m_w->presetHint) {
            m_w->presetHint->setText(slime::ui::t("ui.7e7cf39ddc4d"));
        }
        updateAdvancedVisibility();   // v3.10.9：自定义方案展开高级开关并显示速度声明
        if (m_w->coverageThresholdRow) m_w->coverageThresholdRow->setVisible(!pattern && isSingleFarmMode());
        return;
    }
    const PresetDef& pd = pattern ? kPresetPattern[idx] : (ringShape ? kPresetRing[idx] : kPresetFarm[idx]);
    m_presetApplying = true;
    // v3.15.x（P1）：方案预设同步勾选「允许同质量重复」，用户可见、不再靠内部覆盖值。
    if (pd.homogeneous >= 0 && m_w->allowHomogeneous)
        m_w->allowHomogeneous->setChecked(pd.homogeneous != 0);
    if (pd.minCoverage >= 0.0 && m_w->minCoverage)
        m_w->minCoverage->setValue(pd.minCoverage);
    if (m_w->stopAtTarget) m_w->stopAtTarget->setChecked(pd.stop);
    if (m_w->smartRange) m_w->smartRange->setChecked(pd.smart);
    if (pd.lockDir >= 0 && m_w->lockDir) m_w->lockDir->setChecked(pd.lockDir != 0);
    if (pd.target > 0 && m_w->targetCount) m_w->targetCount->setValue(pd.target);
    m_presetApplying = false;
    applyResultConflicts();

    updateAdvancedVisibility();
    if (m_w->presetHint) {
        const QString desc = slime::ui::t(pd.hint);
        m_w->presetHint->setText(desc);
    }
}

// v3.10.9（用户要求）：① 自定义方案的速度声明；② 高级开关仅在「自定义」或「环形」时显示
void MainWindow::updatePresetDisclaimer()
{
    if (!m_w || !m_w->presetCombo) return;
    const bool pattern = m_w->strictRadio && m_w->strictRadio->isChecked();
    const bool ringShape = !pattern && m_w->shapeRingRadio && m_w->shapeRingRadio->isChecked();
    const int customIdx = pattern ? 3 : (ringShape ? 3 : 7);
    const bool custom = m_w->presetCombo->currentIndex() == customIdx;
    if (m_w->presetDisclaimer) m_w->presetDisclaimer->setVisible(custom);
    if (custom && !m_customDisclaimerLogged) {
        m_customDisclaimerLogged = true;
        addFeedback(2, slime::ui::tr(slime::ui::t("ui.75418b9be246")));
    }
}

void MainWindow::updateAdvancedVisibility()
{
    if (!m_w) return;
    const bool advanced = m_w->advancedToggle && m_w->advancedToggle->isChecked();
    const bool pattern = isPatternSearch();
    const bool single = isSingleFarmMode();
    const bool multi = isMultiFarmMode();
    if (m_w->advancedGroup) m_w->advancedGroup->setVisible(advanced);
    if (m_w->advancedHint) m_w->advancedHint->setVisible(advanced);
    if (m_w->allowHomogeneous) m_w->allowHomogeneous->setVisible(advanced);
    if (m_w->coverageThresholdRow) m_w->coverageThresholdRow->setVisible(advanced && single);
    if (m_w->startPointRow) m_w->startPointRow->setVisible(advanced);
    if (m_w->useCache) m_w->useCache->setVisible(advanced && m_w->bedrockRadio && m_w->bedrockRadio->isChecked());
    if (m_w->lockDir) m_w->lockDir->setVisible(advanced && pattern);
    if (m_w->stopAtTarget) m_w->stopAtTarget->setVisible(false);
    if (m_w->smartRange) m_w->smartRange->setVisible(false);
    if (m_w->gpuLimitSpin) m_w->gpuLimitSpin->setVisible(false);
    if (m_w->multiModeRow) m_w->multiModeRow->setVisible(advanced && multi);
    else if (m_w->multiMode) m_w->multiMode->setVisible(advanced && multi);
    if (m_w->resultGroup) m_w->resultGroup->setVisible(true);
}

void MainWindow::markPresetCustom(const QString& reason)
{
    if (m_presetApplying || !m_w || !m_w->presetCombo) return;
    const bool pattern = (m_presetPatternMode == 1);
    const bool ringShape = !pattern && m_w->shapeRingRadio && m_w->shapeRingRadio->isChecked();
    const int customIdx = pattern ? 3 : (ringShape ? 3 : 7);
    if (m_w->presetCombo->currentIndex() == customIdx) return;
    m_presetApplying = true;
    m_w->presetCombo->setCurrentIndex(customIdx);
    m_presetApplying = false;
    m_presetLastIndex = customIdx;
    if (m_w->presetHint) {
        m_w->presetHint->setText(slime::ui::t("ui.fed55636b818").arg(reason));
    }
    updateAdvancedVisibility();
}

// v3.5.6：区域形状 = 环形覆盖时，把「正方形/密度搜索」相关控件全部置灰
void MainWindow::updateSearchShapeEnabled()
{
    if (!m_w || !m_w->shapeRow) return;
    const bool pattern = isPatternSearch();
    // v3.15.6.1：多人农场只在「Java 1.18+」可选；基岩版/旧版 Java 自动禁用并回退单人农场。
    const bool javaPlatform = m_w->javaRadio && m_w->javaRadio->isChecked();
    const bool multiAllowed = javaPlatform && slime::isJavaVersion118OrLater(m_mapJavaVersionId);
    if (m_w->shapeSquareRadio && !pattern) {
        const bool wasChecked = m_w->shapeSquareRadio->isChecked();
        m_w->shapeSquareRadio->setEnabled(multiAllowed);
        m_w->shapeSquareRadio->setToolTip(
            multiAllowed ? slime::ui::t("ui.farmMode.multiTip")
                         : (javaPlatform
                                ? slime::ui::t("ui.multiFarm.onlyJava118")
                                      .arg(QString::fromUtf8(
                                          slime::BiomeMap::labelForVersionId(m_mapJavaVersionId)))
                                : slime::ui::t("ui.multiFarm.onlyJava")));
        if (!multiAllowed && wasChecked && isFarmSearch()) {
            QSignalBlocker bs(m_w->shapeSquareRadio);
            QSignalBlocker br(m_w->shapeRingRadio);
            m_w->shapeSquareRadio->setChecked(false);
            if (m_w->shapeRingRadio) m_w->shapeRingRadio->setChecked(true);
        }
    }
    const bool multi = isMultiFarmMode();
    const bool single = isSingleFarmMode();
    const int uiMode = pattern ? 0 : (multi ? 2 : 1);
    if (m_lastSearchUiMode >= 0 && m_lastSearchUiMode != uiMode) {
        // 切换搜索大类/农场子类时清空旧结果、地图覆盖层与进度行，避免多人农场状态残留。
        clearResultsForNewSearch();
        if (m_w->progress) {
            m_w->progress->setRange(0, 1000);
            m_w->progress->setValue(0);
        }
        if (m_w->progressInfo) m_w->progressInfo->clear();
        if (m_w->progressStage) m_w->progressStage->setText(slime::ui::t("ui.72b0bb777554"));
        if (m_w->progressEta) m_w->progressEta->clear();
        if (m_w->progressPercent) m_w->progressPercent->clear();
    }
    m_lastSearchUiMode = uiMode;

    // ① 搜索内容：图案编辑器 / 农场类型（单人、多人）
    if (m_w->strictPanel) m_w->strictPanel->setVisible(pattern);
    if (m_w->shapeRow) m_w->shapeRow->setVisible(!pattern);
    if (m_w->multiFarmPanel) m_w->multiFarmPanel->setVisible(multi);

    // 多人农场：隐藏普通范围/方案/目标要求，使用专用输入面板
    if (m_w->searchMethodGroup) m_w->searchMethodGroup->setVisible(single);
    if (m_w->requirementGroup) m_w->requirementGroup->setVisible(!multi);

    // ③ 结果要求：单人农场保留原环形要求；图案保留图案要求；多人农场整套隐藏
    if (m_w->ringOpts) m_w->ringOpts->setVisible(single);
    if (m_w->ringScanRow) m_w->ringScanRow->setVisible(single);
    // 方形密度已移除：匹配算法块不再出现在任何模式。
    if (m_w->smartRange) {
        m_w->smartRange->setVisible(false);
        m_w->smartRange->setEnabled(false);
    }
    if (m_w->stopAtTarget) m_w->stopAtTarget->setVisible(false);
    // 方形密度已彻底移除；保留对象但永不可见（后续清理）

    const bool bedrockVersion = m_w->bedrockRadio && m_w->bedrockRadio->isChecked();
    if (m_w->simDistanceRow) m_w->simDistanceRow->setVisible(single && bedrockVersion);
    updateSimDistanceNote();

    // v3.15.0：结果区模式标注只显示新的搜索大类/子模式。
    if (m_w->modeHeader) {
        const QString modeName = multi ? slime::ui::t("ui.farmMode.multi")
                                       : (single ? slime::ui::t("ui.farmMode.single")
                                                 : slime::ui::t("ui.searchKind.pattern"));
        m_w->modeHeader->setText(slime::ui::t("ui.ff768c1de692").arg(modeName));
    }
    if (m_w->modeWarn) m_w->modeWarn->setVisible(false);

    if (multi) updateMultiFarmEstimate();
    applyResultConflicts();
    if (single) {
        setStatus(slime::ui::tr(slime::ui::t("ui.9e6da9fa6c38")));
    }
    updateAdvancedVisibility();
    // v3.15.6.0：单人/多人农场切换、版本变化后统一重算开始按钮状态。
    updateStartEnabled();
}

// v3.16.x：搜索大类 / 农场子模式
bool MainWindow::isPatternSearch() const
{
    return m_w && m_w->strictRadio && m_w->strictRadio->isChecked();
}
bool MainWindow::isFarmSearch() const
{
    return m_w && m_w->farmRadio && m_w->farmRadio->isChecked();
}
bool MainWindow::isSingleFarmMode() const
{
    return isFarmSearch() && m_w->shapeRingRadio && m_w->shapeRingRadio->isChecked();
}
bool MainWindow::isMultiFarmMode() const
{
    return isFarmSearch() && m_w->shapeSquareRadio && m_w->shapeSquareRadio->isChecked();
}

// v3.5.5：环形覆盖搜索 —— 1 格精度找「半径 128 内覆盖史莱姆刷怪面积最大」的站位

