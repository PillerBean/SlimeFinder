// v3.12.0：配置/GPU 探测/主题/菜单与工具栏等基础逻辑。
//
// v3.15.2（UI 需求 2：单位迁移盘点）：config.json 的读写键 = version / search(seed,targetCount) /
// cache / gpu / log / terminal / settings / gpuBench / window。多人农场的搜索中心、搜索范围、
// 收集范围、K、时间预算**从未写入 config.json**（旧实现见 git 3.15.x 的 writeConfigFile，无
// multiFarm 相关键；本文件的写入清单也没有这些键）。因此 3.15.2 把输入单位改成
// 「主世界区块 / 地狱格 / 小时」后，不存在旧「方块 / 分钟」持久值被静默误读的问题：
// 每次启动多人农场控件都以新单位的安全默认值创建（0 区块中心、128 区块范围、64 地狱格收集、
// 4 个地狱门、0.5 小时）。若未来版本要持久化这些输入，必须先加单位 schema 键
// （例如 settings.multiFarmInputUnits: 2），再按 schema 迁移，不得直接复用旧值。

int MainWindow::versionBound() const noexcept
{
    return m_w->bedrockRadio->isChecked() ? kBedrockBoundChunk : kJavaBoundChunk;
}

int64_t MainWindow::cacheMaxBytes() const
{
    // config.json: { "cache": { "maxSizeMB": 5120 } }
    int64_t mb = 5120;
    std::ifstream in(appDirPath() / kConfigFileName);
    if (in) {
        std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        const auto pos = content.find("maxSizeMB");
        if (pos != std::string::npos) {
            const auto colon = content.find(':', pos);
            if (colon != std::string::npos) {
                try {
                    size_t end = 0;
                    const long long v = std::stoll(content.substr(colon + 1), &end);
                    if (v > 0 && v <= 1 << 20) mb = v; // 1MB ~ 1TB 合理范围
                } catch (...) {
                }
            }
        }
    }
    return mb * 1024 * 1024;
}

// ---------------- v3.2.1：GPU 开关与可用性探测 ----------------

// config.json gpu.enabled（缺省 false；GPU 只由侧栏开关启用，检测通过不自动开启）
bool MainWindow::gpuEnabledFromConfig() const
{
    const char* env = std::getenv("SLIME_GPU");
    if (env) {
        if (std::string(env) == "0") return false;
        if (std::string(env) == "1") return true;
    }
    bool enabled = false; // v3.18.x：默认关闭；只在用户切换侧栏开关后启用
    // v3.3.0：改为精确取值 —— 旧写法“取 enabled 之后整段文本里是否含 1/true”会被其它配置块的数字误判为启用。
    enabled = cfgBool(appDirPath() / kConfigFileName, "gpu.enabled", false);
    return enabled;
}

void MainWindow::saveGpuEnabledToConfig(bool enabled)
{
    writeConfigFile(enabled, m_terminal ? m_terminal->history() : QStringList());
}

// ---------------- v3.15.4（GPU 开关审计）：主开关 / 次级选项 / 统一注入入口 ----------------

// GPU 主开关的**实时**状态（用户勾选「启用 GPU 加速」）。所有运行时决定都必须看它，
// 不能用 m_gpuAvailable/m_gpuScan 代替 —— 那是「上次检测结果」，取消勾选后依然为真。
bool MainWindow::gpuAccelerationEnabled() const
{
    return m_w && m_w->gpuCheck && m_w->gpuCheck->isChecked();
}

// 次级 GPU 选项（图案流式 / 占用率上限）→ 引擎环境变量。
// 旧实现只在 wholeMapOptions()（整图估算确认弹窗）里写环境变量，普通搜索/环形/多人
// 搜索根本不会应用这两个开关；主开关关闭时这里强制 pattern=0、limit=100（引擎即使收到
// 旧会话残留的 GpuScan 也不会再走图案 GPU 流式/限速路径）。
void MainWindow::applyGpuRuntimeTuningEnv() const
{
    const bool on = gpuAccelerationEnabled();
    const bool stream = on && m_settings.gpuPatternStream;
    const int limit = on ? std::clamp(m_settings.gpuLimitPercent, 10, 100) : 100;
    _putenv_s("SLIME_GPU_PATTERN", stream ? "1" : "0");
    char buf[16] = {0};
    std::snprintf(buf, sizeof(buf), "%d", limit);
    _putenv_s("SLIME_GPU_MAX_PCT", buf);
}

// 主开关关闭时禁用「图案 GPU 流式 / GPU 占用率」次级控件（搜索运行期由 setInputsEnabled 锁定，
// 这里额外排除「终端命令在搜索中改状态」的窗口，避免次级控件在运行期被重新启用）。
void MainWindow::updateGpuSecondaryEnabled()
{
    if (!m_w) return;
    const bool running = m_running || m_ringSearching || m_multiFarmSearching || m_buildActive;
    const bool on = gpuAccelerationEnabled() && !running;
    if (m_w->gpuStreamCheck) m_w->gpuStreamCheck->setEnabled(on);
    if (m_w->gpuLimitSpin) m_w->gpuLimitSpin->setEnabled(on);
}

// 新建搜索/规划任务前取 GPU 会话的唯一入口：主开关关闭 ⇒ 一律 nullptr（不注入）；
// 已启用但未探测/上次失败 ⇒ 先探测一次；不可用 ⇒ nullptr（调用方回退 CPU）。
slime::GpuScan* MainWindow::gpuScanForNewRun()
{
    if (!gpuAccelerationEnabled()) return nullptr;
    const bool retryFailedProbe = m_gpuProbeDone && !m_gpuAvailable;
    if (!m_gpuProbeDone || retryFailedProbe) ensureGpuScanOnce(retryFailedProbe);
    return (m_gpuScan && m_gpuAvailable) ? m_gpuScan.get() : nullptr;
}

// v3.3.0：统一 config.json 写回（version / search / cache / gpu / log / terminal 整体覆盖）。
// 注意：先读取需保留的值，再截断写入（否则会读到自己清空后的文件）。
// ---------------- v3.4.12：config.json 写入的 JSON 转义 ----------------
// 为什么需要：本项目自写的 config.json 是「手工拼接」出来的，字符串值原先原样写入。
//   * 种子 / 缓存目录 / 日志子目录 里的 " 与反斜杠会让文件变成非法 JSON（外部解析器读不回来）；
//   * 某些 OpenCL 驱动返回的设备名不是 UTF-8（本机实测被写成 GBK 乱码），
//     会让整个文件不再是合法 UTF-8。
// 这里统一转义：引号 / 反斜杠 / 控制字符按 JSON 规则转义，非法 UTF-8 字节替换为 U+FFFD。
static std::string jsonEscapeUtf8(const std::string& s)
{
    std::string out;
    out.reserve(s.size() + 8);
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c == '"') {
            out += "\\\"";
            ++i;
            continue;
        }
        if (c == '\\') {
            out += "\\\\";
            ++i;
            continue;
        }
        if (c < 0x20) {
            char buf[8] = {0};
            std::snprintf(buf, sizeof(buf), "\\u%04X", static_cast<unsigned>(c));
            out += buf;
            ++i;
            continue;
        }
        if (c < 0x80) {
            out += static_cast<char>(c);
            ++i;
            continue;
        }
        int n = 0;
        if ((c & 0xE0) == 0xC0) n = 2;
        else if ((c & 0xF0) == 0xE0) n = 3;
        else if ((c & 0xF8) == 0xF0) n = 4;
        bool ok = (n > 0) && (i + static_cast<size_t>(n) <= s.size());
        for (int k = 1; ok && k < n; ++k) {
            ok = ((static_cast<unsigned char>(s[i + static_cast<size_t>(k)]) & 0xC0) == 0x80);
        }
        if (ok) {
            out.append(s, i, static_cast<size_t>(n));
            i += static_cast<size_t>(n);
        } else {
            out += "\xEF\xBF\xBD"; // U+FFFD（替换非法字节，保证文件仍是合法 UTF-8）
            ++i;
        }
    }
    return out;
}

static std::string jsonEscapeUtf8(const QString& s)
{
    return jsonEscapeUtf8(s.toUtf8().toStdString());
}

// v3.3.4（任务书 4.1/4.3/2.3/2.4）：新增 search.seed / search.targetCount（默认空 / 1）、
// log.mode（默认 off，需用户主动开启）、terminal.history（最多 100 条）。
void MainWindow::writeConfigFile(bool gpuEnabled, const QStringList& terminalHistory)
{
    const auto path = appDirPath() / kConfigFileName;
    // v3.13.8: use the live setting. Re-reading the old file here wrote the stale value back,
    // so "raise cache limit" / settings changes never survived a restart.
    const int cacheMB = (m_settings.cacheMaxMB > 0) ? m_settings.cacheMaxMB
                                                    : cfgInt(path, "cache.maxSizeMB", 5120);
    const QString seed = (m_w && m_w->seedEdit) ? m_w->seedEdit->text().trimmed() : QString();
    const int targetCount = (m_w && m_w->targetCount) ? m_w->targetCount->value() : 1;
    const char* logModeName = "off";
    if (slime::LogBus::mode() == slime::LogMode::Brief) logModeName = "brief";
    else if (slime::LogBus::mode() == slime::LogMode::Detailed) logModeName = "detailed";

    std::ofstream out(path, std::ios::trunc);
    if (!out) return;
    out << "{\n"
        << "  \"version\": \"" << kAppVersion << "\",\n"
        << "  \"search\": {\n"
        << "    \"seed\": \"" << jsonEscapeUtf8(seed) << "\",\n"
        << "    \"targetCount\": " << targetCount << "\n  },\n"
        << "  \"cache\": {\n    \"maxSizeMB\": " << cacheMB << "\n  },\n"
        << "  \"gpu\": {\n    \"enabled\": " << (gpuEnabled ? "true" : "false") << "\n  },\n"
        << "  \"log\": {\n    \"mode\": \"" << logModeName << "\"\n  },\n"
        << "  \"terminal\": {\n    \"history\": [";
    for (int i = 0; i < terminalHistory.size(); ++i) {
        out << (i ? ", " : "") << "\"" << jsonEscapeUtf8(terminalHistory[i]) << "\"";
    }
    out << "]\n  },\n";
    // v3.3.5（优化 5）：程序设置（与主界面共享的默认值，双向同步）
    out << "  \"settings\": {\n"
        << "    \"wheelAdjust\": " << (m_settings.wheelAdjust ? "true" : "false") << ",\n"
        << "    \"rememberWindow\": " << (m_settings.rememberWindow ? "true" : "false") << ",\n"
        << "    \"autoRestart\": " << (m_settings.autoRestart ? "true" : "false") << ",\n"
        << "    \"defaultThreads\": " << m_settings.defaultThreads << ",\n"
        << "    \"defaultTargetCount\": " << m_settings.defaultTargetCount << ",\n"
        << "    \"uiVersion\": 2,\n"
        << "    \"defaultPreset\": \"" << jsonEscapeUtf8(m_settings.defaultPreset) << "\",\n"
        << "    \"defaultGpu\": " << (m_settings.defaultGpu ? "true" : "false") << ",\n"
        << "    \"defaultStopAtTarget\": " << (m_settings.defaultStopAtTarget ? "true" : "false") << ",\n"
        << "    \"autoLoadCache\": " << (m_settings.autoLoadCache ? "true" : "false") << ",\n"
        << "    \"cacheDir\": \"" << jsonEscapeUtf8(m_settings.cacheDir) << "\",\n"
        << "    \"cacheMaxMB\": " << m_settings.cacheMaxMB << ",\n"
        << "    \"prescanCacheMaxMB\": " << m_settings.prescanCacheMaxMB << ",\n"
        << "    \"logAtStartup\": " << (m_settings.logAtStartup ? "true" : "false") << ",\n"
        << "    \"logLevel\": " << m_settings.logLevel << ",\n"
        << "    \"logSubDir\": \"" << jsonEscapeUtf8(m_settings.logSubDir) << "\",\n"
        << "    \"logKeepDays\": " << m_settings.logKeepDays << ",\n"
        << "    \"logAutoScroll\": " << (m_settings.logAutoScroll ? "true" : "false") << ",\n"
        << "    \"logMaxLines\": " << m_settings.logMaxLines << ",\n"
        << "    \"showGpuReminder\": " << (m_settings.showGpuReminder ? "true" : "false") << ",\n"
        << "    \"largeRangeWarnChunks\": " << m_settings.largeRangeWarnChunks << ",\n"
        << "    \"theme\": \"" << jsonEscapeUtf8(m_settings.theme) << "\",\n"
        << "    \"language\": \"" << jsonEscapeUtf8(m_settings.language) << "\",\n"
    << "    \"mapVersion\": " << m_mapJavaVersionId << ",\n"
    << "    \"mapVersionSchema\": 2,\n"
    << "    \"worldGen\": " << static_cast<int>(m_worldGen.type) << ",\n"
    << "    \"singleBiome\": " << m_worldGen.singleBiomeId << ",\n"
        << "    \"fullscreenMode\": \"" << jsonEscapeUtf8(m_settings.fullscreenMode) << "\",\n"
        << "    \"soundOnComplete\": " << (m_settings.soundOnComplete ? "true" : "false") << ",\n"
        << "    \"soundVolume\": " << m_settings.soundVolume << ",\n"
        << "    \"crashDump\": " << (m_settings.crashDump ? "true" : "false") << ",\n"
        << "    \"debugMode\": " << (m_settings.debugMode ? "true" : "false") << ",\n"
    << "    \"timingFitEnabled\": " << (m_settings.timingFitEnabled ? "true" : "false") << ",\n"
        // v3.3.9（任务书 二）：资源控制
        << "    \"cpuLimitPercent\": " << m_settings.cpuLimitPercent << ",\n"
        << "    \"gpuLimitPercent\": " << m_settings.gpuLimitPercent << ",\n"
        << "    \"gpuPatternStream\": " << (m_settings.gpuPatternStream ? "true" : "false") << ",\n"
        << "    \"memLimitMB\": " << m_settings.memLimitMB << ",\n"
        << "    \"allowHomogeneousResults\": " << (m_settings.allowHomogeneousResults ? "true" : "false") << ",\n"
        // v3.15.3（用户反馈：保存的 GPU 选项重启后未检测）：删除 autoCheckGpuAtStartup 用户开关。
        // 语义改为「GPU 启用 → 启动时自动检测」，因此不再写该键；旧配置里的同名键在读取时
        // 被忽略（cfgBool 不命中即用默认值），下一次写盘自然迁移掉。
        << "    \"updateReminderDays\": " << m_settings.updateReminderDays << ",\n"
        // v3.5.18：高级调试参数
        << "    \"rateUnit\": " << m_settings.rateUnit << ",\n"
        << "    \"bedrockSimulationDistance\": " << m_settings.bedrockSimulationDistance << ",\n"
        << "    \"ringCoarseStep\": " << m_settings.ringCoarseStep << ",\n"
        << "    \"ringStatBands\": " << m_settings.ringStatBands << "\n  },\n";
    // v3.3.5（Bug 6）：实测基准缓存（含设备名与核心数，硬件变化时自动失效重测）
    // v3.3.6（任务书 Bug 2）：不再写入 crossLo/crossHi（交叉点已彻底移除）
    out << "  \"gpuBench\": {\n"
        << "    \"cpuRate\": " << m_gpuBenchCpuRate << ",\n"
        << "    \"gpuRate\": " << m_gpuBenchGpuRate << ",\n"
        << "    \"device\": \"" << jsonEscapeUtf8(m_gpuScan ? m_gpuScan->deviceName() : std::string())
        << "\",\n"
        << "    \"cores\": " << std::thread::hardware_concurrency() << "\n  },\n";
    // v3.3.5（优化 5）：窗口大小位置记忆
    out << "  \"window\": {\n    \"w\": " << width() << ",\n    \"h\": " << height()
        << ",\n    \"x\": " << x() << ",\n    \"y\": " << y() << "\n  }\n}\n";
    ++m_configWriteCount; // v3.4.11：config.json 实际写入次数（自检断言「合并写」生效）
}

// v3.15.3：启动时恢复 GPU 选项 —— 用户可见选项只剩「启用 GPU 加速」复选框与
//   「设置 → 默认启用 GPU」（settings.defaultGpu）。两者任一为真 ⇒ 复选框勾选。
//   * 不在本函数里探测 OpenCL（保持「界面先起来、再探测」的原防崩顺序）；
//   * 不用 onGpuCheckChanged（恢复不是用户操作，不应触发写盘/提醒/基准）。
void MainWindow::restoreGpuOptionAtStartup()
{
    if (!m_w || !m_w->gpuCheck) return;
    const bool fromConfig = gpuEnabledFromConfig();
    // 旧版 settings.defaultGpu 不再具有启动自动启用语义；GPU 只能由硬件面板开关显式开启。
    if (m_settings.defaultGpu) {
        m_settings.defaultGpu = false;
        Logger::info("忽略旧 settings.defaultGpu=true：GPU 只能由硬件面板开关显式启用");
    }
    const bool enabled = fromConfig;
    {
        QSignalBlocker block(m_w->gpuCheck);
        m_w->gpuCheck->setChecked(enabled);
    }
    if (enabled) {
        Logger::info("启动恢复 GPU 选项：已启用（来源：" +
                     std::string(fromConfig ? "config gpu.enabled" : "settings.defaultGpu") +
                     "；启动时自动检测可用性）");
    } else {
        Logger::info("启动恢复 GPU 选项：未启用（勾选后自动检测）");
    }
    // v3.15.4：次级 GPU 选项随主开关的初始状态收敛；引擎环境变量也按初始状态写好。
    applyGpuRuntimeTuningEnv();
    updateGpuSecondaryEnabled();
}

// v3.15.3（用户反馈：保存的 GPU 选项重启后未检测）：删除 autoCheckGpuAtStartup 开关后，
//   **只要 GPU 已启用（config 恢复或本次勾选）就在启动时自动检测一次**；已禁用则明确显示
//   「未启用」，不再出现「已恢复启用却显示未检测」的矛盾状态。
//   仍用 0ms 单次定时器（见构造函数）把探测排到主界面画出之后，避免无/异常 OpenCL 驱动
//   环境下启动阶段直接闪退时用户看不到界面。
void MainWindow::maybeAutoCheckGpuAtStartup()
{
    if (!m_w || !m_w->gpuCheck) return;
    const bool enabled = m_w->gpuCheck->isChecked();
    if (enabled) {
        // v3.17.2: do not block the first paint/event loop on OpenCL driver
        // initialization. The explicit UI self-test still uses the synchronous
        // path so its startup assertions stay deterministic.
        if (qEnvironmentVariableIntValue("SLIME_UI315_GPU") == 1) {
            const bool retryFailedProbe = m_gpuProbeDone && !m_gpuAvailable;
            Logger::info(retryFailedProbe ? "启动时 GPU 已启用：重新检测可用性（上次检测失败）…"
                                          : "启动时 GPU 已启用：自动检测可用性…");
            ensureGpuScanOnce(retryFailedProbe);
            updateGpuStatusUi();
            const QString st = m_w->gpuStatus ? m_w->gpuStatus->text() : QString();
            addFeedback(2, slime::ui::tr(slime::ui::t("ui.6c72f02735ba")).arg(st));
            slime::IncidentLog::note("启动检测 GPU（已启用）：" + st.toStdString());
            return;
        }
        startGpuProbeAsync();
        return;
    }
    // GPU 未启用时不在启动阶段初始化 OpenCL：异常驱动可能直接崩溃原生代码，
    // 且未启用时没有任何运行时收益。需要检测时由用户点击“检测一次”显式触发。
    updateGpuStatusUi(); // 明确显示「未启用」，而不是保留上一次的检测文案
    Logger::info("启动时 GPU 未启用：跳过 OpenCL 初始化，等待用户手动检测");
    slime::IncidentLog::note("启动未检测 GPU：未启用，避免驱动初始化风险");
}

static std::filesystem::path gpuSessionMarkerPath();

void MainWindow::startGpuProbeAsync()
{
    // 运行中的搜索/构建持有 GpuScan 裸指针；此时探测替换适配器会造成悬空指针。
    if (m_running || m_ringSearching || m_multiFarmSearching || m_buildActive) {
        Logger::info("GPU 检测请求被忽略：搜索或缓存构建进行中");
        return;
    }
    if (m_gpuProbeFuture.valid()) return;
    if (!m_w || !m_w->gpuCheck) return;
    m_gpuProbeDone = false;
    m_gpuAvailable = false;
    m_gpuProbeReason.clear();
    if (m_w->gpuStatus) m_w->gpuStatus->setText(slime::ui::t("ui.1410899e1131"));
    updateGpuStatusUi();
    QApplication::processEvents(QEventLoop::AllEvents, 20);
    Logger::info("GPU 后台自检中（界面不阻塞；仅自检失败时整次改用 CPU）…");
    // 崩溃标记：探测期间进程异常退出时，下次启动不再自动触碰 GPU。
    { std::ofstream marker(gpuSessionMarkerPath(), std::ios::trunc); marker << "probe\n"; }
    try {
        m_gpuProbeFuture = std::async(std::launch::async, []() {
            std::string err;
            try {
                std::unique_ptr<slime::GpuScan> scan = slimegpu::createGpuScanAdapter(&err);
                // v3.19.0（strict-backend）：真实 GPU 自检（设备/内核/parity/分配）在后台线程完成。
                if (scan && scan->available()) {
                    std::string report, selfErr;
                    bool ok = scan->isGpuDevice();
                    if (!ok) selfErr = "不是真实的物理 GPU 设备（拒绝 OpenCL CPU/加速器设备）";
                    if (ok) ok = scan->selfCheck(&report, &selfErr);
                    if (!ok) {
                        if (err.empty()) err = selfErr.empty() ? "GPU 自检失败" : selfErr;
                        else err += "；" + selfErr;
                        scan.reset();
                    } else if (!report.empty()) {
                        std::fprintf(stderr, "[gpu] self-check PASS\n%s\n", report.c_str());
                        std::fflush(stderr);
                    }
                }
                return std::make_pair(std::shared_ptr<slime::GpuScan>(std::move(scan)), err);
            } catch (const std::exception& e) {
                err = std::string("OpenCL 探测异常：") + e.what();
            } catch (...) {
                err = "OpenCL 探测未知异常";
            }
            return std::make_pair(std::shared_ptr<slime::GpuScan>(), err);
        });
    } catch (const std::exception& e) {
        std::error_code ec;
        std::filesystem::remove(gpuSessionMarkerPath(), ec);
        m_gpuProbeDone = true;
        m_gpuAvailable = false;
        m_gpuProbeReason = std::string("后台探测线程创建失败：") + e.what();
        updateGpuStatusUi();
        return;
    }
    if (!m_gpuProbePoll) {
        m_gpuProbePoll = new QTimer(this);
        m_gpuProbePoll->setInterval(50);
        connect(m_gpuProbePoll, &QTimer::timeout, this, &MainWindow::pollGpuProbeAsync);
    }
    m_gpuProbePoll->start();
}

void MainWindow::pollGpuProbeAsync()
{
    if (!m_gpuProbeFuture.valid()) {
        if (m_gpuProbePoll) m_gpuProbePoll->stop();
        return;
    }
    if (m_gpuProbeFuture.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) return;
    finishGpuProbeAsync();
}

void MainWindow::finishGpuProbeAsync()
{
    if (!m_gpuProbeFuture.valid()) return;
    std::pair<std::shared_ptr<slime::GpuScan>, std::string> result;
    try {
        result = m_gpuProbeFuture.get();
    } catch (const std::exception& e) {
        result = { std::shared_ptr<slime::GpuScan>(), std::string("探测 future 异常：") + e.what() };
    } catch (...) {
        result = { std::shared_ptr<slime::GpuScan>(), "探测 future 未知异常" };
    }
    { std::error_code ec; std::filesystem::remove(gpuSessionMarkerPath(), ec); }
    if (m_gpuProbePoll) m_gpuProbePoll->stop();
    m_gpuProbeDone = true;
    m_gpuScan = std::move(result.first);
    m_gpuAvailable = static_cast<bool>(m_gpuScan) && m_gpuScan->available();
    m_gpuProbeReason = std::move(result.second);
    if (!m_gpuAvailable) m_gpuScan.reset();
    if (m_gpuAvailable) {
        Logger::info("GPU 自检结果：通过（真实 GPU、必需内核、CPU/GPU parity、分配契约）");
    } else {
        Logger::info("GPU 自检结果：不可用，本次将使用纯 CPU 路径" +
                     (m_gpuProbeReason.empty() ? std::string() : "：" + m_gpuProbeReason));
    }
    applyGpuRuntimeTuningEnv();
    updateGpuStatusUi();
    updateGpuSecondaryEnabled();
    if (m_w && m_w->gpuCheck && m_w->gpuCheck->isChecked()) {
        const QString st = m_w->gpuStatus ? m_w->gpuStatus->text() : QString();
        addFeedback(2, slime::ui::tr(slime::ui::t("ui.6c72f02735ba")).arg(st));
        slime::IncidentLog::note("启动检测 GPU（已启用）：" + st.toStdString());
    }
}

bool MainWindow::waitForGpuProbe(int timeoutMs)
{
    if (!m_gpuProbeFuture.valid()) return true;
    if (timeoutMs >= 0 &&
        m_gpuProbeFuture.wait_for(std::chrono::milliseconds(timeoutMs)) != std::future_status::ready) {
        return false;
    }
    finishGpuProbeAsync();
    return true;
}

// v3.6.2：GPU 驱动冲突兜底 —— 用标记文件检测「上次是不是死在 GPU 路径上」。
//   进入 GPU 探测/搜索前写标记，正常结束删掉；下次启动还看到标记 ⇒ 上一次多半是驱动崩的，
//   自动关闭 GPU 并提示，避免每次启动都崩一次。
static std::filesystem::path gpuSessionMarkerPath()
{
    return std::filesystem::path(QCoreApplication::applicationDirPath().toStdWString()) / "gpu_session.flag";
}

// v3.6.4：英文模式下周期性重翻译 —— 界面上很多文本是运行时才设置的
//   （GPU 状态、线程提示、构建预估、对话框正文），一次性 applyLanguage 抓不到。
//   每 500ms 只对英文生效，命中翻译表才改写，开销可忽略。
// v3.6.6（用户要求）：自动重启 —— 起一个新进程再退出当前进程
void MainWindow::restartApplication()
{
    if (m_uiQuiet) return;   // 自检绝不重启
    const QString exe = QCoreApplication::applicationFilePath();
    QStringList args = QCoreApplication::arguments();
    if (!args.isEmpty()) args.removeFirst();
    if (QProcess::startDetached(exe, args)) {
        std::fprintf(stderr, "[\u91cd\u542f] \u5df2\u542f\u52a8\u65b0\u5b9e\u4f8b\uff0c\u5f53\u524d\u8fdb\u7a0b\u9000\u51fa\n");
        QCoreApplication::quit();
    } else {
        addFeedback(3, slime::ui::tr(slime::ui::t("ui.ed7d8b8345fb")));
    }
}

void MainWindow::startLanguageWatch()
{
    if (m_langTimer) return;
    m_langTimer = new QTimer(this);
    m_langTimer->setInterval(500);
    connect(m_langTimer, &QTimer::timeout, this, [this]() {
        if (!slime::ui::isEnglish()) return;   // v3.6.6：中文模式不巡检
        applyLanguage();
    });
    m_langTimer->start();
}

void MainWindow::checkGpuCrashLoopOnStartup()
{
    std::error_code ec;
    const auto marker = gpuSessionMarkerPath();
    if (!std::filesystem::exists(marker, ec)) return;
    std::filesystem::remove(marker, ec);
    // 上一次没走到"正常结束"：强制关掉 GPU，写进配置
    if (m_settings.defaultGpu || (m_w->gpuCheck && m_w->gpuCheck->isChecked())) {
        m_settings.defaultGpu = false;
        if (m_w->gpuCheck) {
            QSignalBlocker block(m_w->gpuCheck);
            m_w->gpuCheck->setChecked(false);
        }
        m_gpuBenchAbort->store(true, std::memory_order_relaxed);
        applyGpuRuntimeTuningEnv();
        updateGpuSecondaryEnabled();
        writeConfigFile(false, m_terminal ? m_terminal->history() : QStringList());
        addFeedback(2, slime::ui::tr(slime::ui::t("ui.4ff59f2e9677")));
        std::fprintf(stderr, "[gpu] 上次会话未正常结束，已自动禁用 GPU 加速\n");
    }
}

void MainWindow::ensureGpuScanOnce(bool forceRetry)
{
    waitForGpuProbe();
    // v3.15.4（GPU 开关审计）：主开关未启用时绝不探测 OpenCL（关闭 = 不碰 GPU，含初始化）。
    //   探测入口只允许来自「勾选动作 / 启动时已启用 / 搜索路径 gpuScanForNewRun()」。
    if (!gpuAccelerationEnabled()) return;
    // v3.2.1（修订）：探测从“启动后台线程”改为“用户勾选时同步执行一次”。
    // 原因：无/异常 OpenCL 驱动环境下，LoadLibrary/驱动初始化可发生原生崩溃（非 C++ 异常，
    // try/catch 无法捕获）；若在启动阶段自动触碰 OpenCL，会直接导致“启动/搜索即闪退”。
    // 勾选是用户主动行为（默认关闭），此时初始化失败仅记录日志并标记不可用，搜索自动回退 CPU。
    // v3.14.1：失败后允许用户重新勾选/重新检测（驱动偶发失败时不永久卡在不可用）。
    if (m_gpuProbeDone && (!forceRetry || m_gpuAvailable)) return;
    m_gpuProbeDone = true;
    m_gpuProbeReason.clear();
    m_gpuAvailable = false;
    if (m_w && m_w->gpuStatus) m_w->gpuStatus->setText(slime::ui::t("ui.1410899e1131"));
    QApplication::processEvents(QEventLoop::AllEvents, 20); // 让“检测中”先上屏
    Logger::info("GPU 初始化/自检中（用户勾选启用；仅自检失败时整次改用 CPU）…");
    std::string err;
    { std::ofstream marker(gpuSessionMarkerPath(), std::ios::trunc); marker << "probe\n"; }
    try {
        m_gpuScan = slimegpu::createGpuScanAdapter(&err);
    } catch (const std::exception& e) {
        err = std::string("初始化异常：") + e.what();
        m_gpuScan.reset();
    } catch (...) {
        err = "初始化未知异常";
        m_gpuScan.reset();
    }
    m_gpuAvailable = static_cast<bool>(m_gpuScan) && m_gpuScan->available();
    m_gpuProbeReason = err;
    if (m_gpuAvailable) {
        // v3.19.0（strict-backend）：真实 GPU + 内核清单 + CPU/GPU parity + 分配契约自检。
        // 自检通过后，GPU 模式不再接受任何 CPU 回退；自检失败是唯一允许整次转 CPU 的入口。
        std::string report, selfErr;
        bool selfOk = m_gpuScan->isGpuDevice();
        if (!selfOk) selfErr = "不是真实的物理 GPU 设备（拒绝 OpenCL CPU/加速器设备）";
        if (selfOk) selfOk = m_gpuScan->selfCheck(&report, &selfErr);
        if (!selfOk) {
            m_gpuAvailable = false;
            m_gpuProbeReason = selfErr.empty() ? "GPU 自检失败" : selfErr;
            m_gpuScan.reset();
        } else if (!report.empty()) {
            std::fprintf(stderr, "[gpu] self-check PASS\n%s\n", report.c_str());
        }
    }
    if (m_gpuAvailable) {
        Logger::info("GPU 自检结果：通过（真实 GPU、必需内核、CPU/GPU parity、分配契约）");
    } else {
        m_gpuScan.reset();
        Logger::info("GPU 自检结果：不可用，本次将使用纯 CPU 路径" +
                     (m_gpuProbeReason.empty() ? std::string() : "：" + m_gpuProbeReason));
    }
    { std::error_code ec; std::filesystem::remove(gpuSessionMarkerPath(), ec); }
    applyGpuRuntimeTuningEnv();   // v3.15.4：探测结果变化后同步次级选项环境变量
    updateGpuStatusUi();
    updateGpuSecondaryEnabled();
}

void MainWindow::onGpuCheckChanged(Qt::CheckState state)
{
    if (m_loadingConfig) return;
    waitForGpuProbe();
    const bool on = (state == Qt::Checked);
    if (!on) {
        // v3.15.4（GPU 开关审计）：取消勾选必须是**全局、立即、可持久**的关闭：
        //   1) 同步清掉「启动时默认启用 GPU」（settings.defaultGpu），否则重启时
        //      restoreGpuOptionAtStartup() 会凭旧默认值把它重新勾上（用户反馈"关不掉"）；
        //   2) 中止仍在跑的 GPU 基准的后续 GPU 测量（允许已发出的单次测量返回）；
        //   3) 次级选项（图案流式/占用率）立即锁定，环境变量立即归零；
        //   4) 设置页同步显示 defaultGpu=false，避免 250ms 自动生效把旧值写回。
        m_settings.defaultGpu = false;
        m_gpuBenchAbort->store(true, std::memory_order_relaxed);
        if (m_settingsPage) syncSettingsPageFromState();
    } else {
        m_gpuBenchAbort->store(false, std::memory_order_relaxed);
    }
    saveGpuEnabledToConfig(on);   // config gpu.enabled 跟随复选框（含 defaultGpu=false 的同步写盘）
    applyGpuRuntimeTuningEnv();
    Logger::info(on ? "GPU 加速已启用（勾选）" : "GPU 加速已关闭（取消勾选；所有新任务改用 CPU）");
    if (on) {
        // v3.14.1：首次勾选或上次检测失败后重新勾选时探测；成功过则不重复触碰 OpenCL。
        ensureGpuScanOnce(m_gpuProbeDone && !m_gpuAvailable);
    }
    updateGpuStatusUi();
    updateGpuSecondaryEnabled();
    // v3.3.6（任务书 Bug 2 + 4.3「显示 GPU 加速提醒」）：勾选时按设置推送「不一定更快」提醒
    if (on && m_settings.showGpuReminder) {
        m_gpuReminderShown = true;
        setStatus(gpuReminderText());
        addFeedback(2, gpuReminderText());
    }
    if (on) startGpuBenchmark(); // v3.3.5（Bug 6）：启用 GPU 时后台测量实测吞吐率
}

// ---------------- v3.3.6（任务书 Bug 2）：GPU 提醒与状态文本 ----------------
//
// 用户决定：**彻底取消交叉点估算相关说法**（静态公式与动态基准给出的结论都不准），
// 因此本版本删除了旧的阈值估算函数与 config 里的 gpuBench.crossLo/crossHi 字段，
// 只在「GPU 开关 tooltip」与「GPU 状态对话框」保留一段统一提醒文案；
// 状态对话框继续显示设备名、显存、计算单元与实测吞吐率（CPU vs GPU）。
QString MainWindow::gpuReminderText() const
{
    return slime::ui::t("ui.2cc41f0950c5");
}

bool MainWindow::darkTheme() const
{
    return slime::ThemeManager::instance().isDark();
}

// v3.3.6（任务书 4.7）：少数必须内联着色的控件随主题刷新，保证深色模式下同样可读
// （内联样式优先级高于全局 QSS，所以这里显式给出两套状态色）
void MainWindow::applyInlineThemeColors()
{
    const bool dark = darkTheme();
    const QString note = dark ? QStringLiteral("#9aa0a6") : QStringLiteral("#767676");
    if (m_w->infoStats) m_w->infoStats->setStyleSheet(QStringLiteral("color:%1;").arg(note));
    if (m_w->modeWarn) {
        m_w->modeWarn->setStyleSheet(dark
            ? QStringLiteral("background:#3A2F12; color:#FFD479; border:1px solid #6B5A20;"
                             " border-radius:3px; padding:3px;")
            : QStringLiteral("background:#FFF3CD; color:#7A5B00; border:1px solid #E0C97F;"
                             " border-radius:3px; padding:3px;"));
    }
    updateGpuStatusUi(); // GPU 状态文字的颜色同样按主题重算
}

// GPU 状态对话框正文（自检直接断言文本，不弹窗）：设备名 / 显存 / 计算单元 / 实测吞吐 + 提醒
QString MainWindow::gpuStatusText() const
{
    QString text;
    // v3.15.4（GPU 开关审计）：主开关关闭时状态对话框也必须如实说「未启用」，
    //   不能因为曾经检测成功就显示「可用（已启用）」误导用户以为 GPU 还在工作。
    if (!gpuAccelerationEnabled()) {
        text = slime::ui::t("ui.207ca70ac3f6");
    } else if (!m_gpuProbeDone) {
        text = slime::ui::t("ui.3d68689da69a");
    } else if (!m_gpuAvailable) {
        text = slime::ui::t("ui.8ecc4126994d");
        if (!m_gpuProbeReason.empty()) {
            text += slime::ui::t("ui.4a18a14dd791").arg(QString::fromStdString(m_gpuProbeReason));
        }
    } else {
        QString dev = slime::ui::t("ui.e606485ff76a");
        if (m_gpuScan) {
            const std::string n = m_gpuScan->deviceName();
            if (!n.empty()) dev = QString::fromStdString(n);
        }
        const uint64_t vramMB = m_gpuScan ? (m_gpuScan->globalMemBytes() / (1024 * 1024)) : 0;
        const uint32_t cu = m_gpuScan ? m_gpuScan->computeUnits() : 0;
        text = slime::ui::t("ui.c7d42c1885f2")
                   .arg(dev)
                   .arg(static_cast<qulonglong>(vramMB))
                   .arg(cu);
        if (m_gpuBenchCpuRate > 0.0 && m_gpuBenchGpuRate > 0.0) {
            text += slime::ui::t("ui.698a93bf3e8b")
                        .arg(m_gpuBenchCpuRate / 1e8, 0, 'f', 2)
                        .arg(m_gpuBenchGpuRate / 1e8, 0, 'f', 2);
        } else {
            text += slime::ui::t("ui.41a80df96e75");
        }
    }
    // 任务书 Bug 2：提醒文案保留在状态对话框的说明文字里
    text += QStringLiteral("\n\n") + gpuReminderText();
    return text;
}

void MainWindow::updateGpuStatusUi()
{
    if (!m_w || !m_w->gpuStatus) return;
    const bool checked = m_w->gpuCheck && m_w->gpuCheck->isChecked();
    QString text;
    if (!checked) {
        // v3.15.3：未启用统一显示「未启用」。旧实现按「是否曾自动检测过」切换
        // 可用/不可用文案，容易让用户误以为 GPU 仍在工作（用户反馈）。
        text = slime::ui::t("ui.207ca70ac3f6");
    } else if (!m_gpuProbeDone) {
        // 已启用但尚未探测（仅可能在探测开始前短暂出现）：给出明确的待检测状态。
        text = slime::ui::t("ui.3d68689da69a");
    } else if (m_gpuAvailable) {
        text = slime::ui::t("ui.c0ba81d5e5b8");
    } else {
        text = slime::ui::t("ui.b47adc07c963");
    }
    m_w->gpuStatus->setText(text);
    const bool pendingProbe = checked && !m_gpuProbeDone;
    // v3.15.4：未启用时用中性灰（旧实现沿用上次检测结果的红/绿，容易让用户以为 GPU 仍在工作）。
    m_w->gpuStatus->setStyleSheet(
        !checked ? (darkTheme() ? QStringLiteral("color:#B8B8B8;") : QStringLiteral("color:#666666;"))
                 : (pendingProbe ? (darkTheme() ? QStringLiteral("color:#B8B8B8;")
                                                : QStringLiteral("color:#666666;"))
                                 : (m_gpuAvailable ? (darkTheme() ? QStringLiteral("color:#7EC97E;")
                                                                  : QStringLiteral("color:#2E6B2E;"))
                                                   : (darkTheme() ? QStringLiteral("color:#FF9E9E;")
                                                                  : QStringLiteral("color:#B03020;")))));
    if (m_w->gpuCheck) {
        // v3.3.6（任务书 Bug 2）：tooltip 只保留提醒文案（不再有阈值提示）
        m_w->gpuCheck->setToolTip(gpuReminderText());
    }
}

// ---------------- UI 构建（v3.3.4 任务书 1：QMainWindow 原生 + Splitter + Tab） ----------------
//
// 结构（严格按任务书 1.1）：
//   QMainWindow
//   ├ QMenuBar / QToolBar / QStatusBar      （全部使用 QMainWindow 原生接口）
//   └ centralWidget → QVBoxLayout
//        └ QSplitter（垂直）
//             ├ QSplitter（水平）
//             │    ├ 左：QWidget → QScrollArea → 6 个 QGroupBox
//             │    └ 右：QWidget → 信息栏 + QTextEdit（结果文本）
//             └ QTabWidget（进度 / 反馈 / 日志 / 命令终端）
//
// 约束：不做折叠、不搬移布局条目（分组控件均在目标分组内直接创建），布局层级 ≤ 8。
#include "MainWindowBuildUi.inc"
void MainWindow::buildMenus()
{
    QMenuBar* bar = menuBar(); // QMainWindow 原生菜单栏

    // ---- 文件(F) ----
    m_menuFile = bar->addMenu(slime::ui::t("ui.a19ce4cf591e"));
    QAction* aImport = m_menuFile->addAction(slime::ui::t("ui.0c909acf4f10"));
    aImport->setShortcut(QKeySequence(QStringLiteral("Ctrl+O")));
    QAction* aExport = m_menuFile->addAction(slime::ui::t("ui.06cee437ec54"));
    aExport->setShortcut(QKeySequence(QStringLiteral("Ctrl+S")));
    connect(aExport, &QAction::triggered, this, &MainWindow::exportResultsToFile);
    m_menuFile->addSeparator();
    QAction* aClearCache = m_menuFile->addAction(slime::ui::t("ui.291952a2abb2"));
    m_menuFile->addSeparator();
    QAction* aQuit = m_menuFile->addAction(slime::ui::t("ui.feecb1e6adec"));
    aQuit->setShortcut(QKeySequence(QStringLiteral("Ctrl+Q")));
    connect(aQuit, &QAction::triggered, this, &QWidget::close);

    // ---- 编辑(E) ----
    m_menuEdit = bar->addMenu(slime::ui::t("ui.aaa1cc842e93"));
    QAction* aCopyRes = m_menuEdit->addAction(slime::ui::t("ui.0d6cb0c3fd91"));
    aCopyRes->setShortcut(QKeySequence(QStringLiteral("Ctrl+C")));
    connect(aCopyRes, &QAction::triggered, this, &MainWindow::copyResults);
    QAction* aCopyCmds = m_menuEdit->addAction(slime::ui::t("ui.b55b79e1c9e9"));
    connect(aCopyCmds, &QAction::triggered, this, &MainWindow::copyAllCommands);
    QAction* aClearRes = m_menuEdit->addAction(slime::ui::t("ui.0fe9f67f7f41"));
    aClearRes->setShortcut(QKeySequence(QStringLiteral("Ctrl+L")));

    // ---- 查看(V) ----
    m_menuView = bar->addMenu(slime::ui::t("ui.05121202d940"));
    // v3.3.5 优化 3：删除「显示设置面板 / 显示结果面板」两项（面板始终可见），
    // 查看菜单只保留「恢复默认布局」。
    QAction* aResetLayout = m_menuView->addAction(slime::ui::t("ui.e003f209ca14"));
    aResetLayout->setShortcut(QKeySequence(QStringLiteral("Ctrl+0")));
    connect(aResetLayout, &QAction::triggered, this, &MainWindow::resetLayout);

    // ---- 工具(T)（「启用日志…」为任务书要求的隐蔽入口）----
    // v3.3.6（任务书 Bug 3）：原「程序设置…」入口已移除 —— 设置改为工具栏上的 [⚙ 设置] 按钮
    m_menuTools = bar->addMenu(slime::ui::t("ui.3b66d0c2fbe9"));
    QAction* aGpu = m_menuTools->addAction(slime::ui::t("ui.e4d209f2e621"));
    connect(aGpu, &QAction::triggered, this, &MainWindow::showGpuStatus);
    QAction* aOpenCacheDir = m_menuTools->addAction(slime::ui::t("ui.50ff9620a061"));
    connect(aOpenCacheDir, &QAction::triggered, this, [this]() {
        QDesktopServices::openUrl(QUrl::fromLocalFile(QString::fromStdWString(appDirPath().wstring())));
        setStatus(slime::ui::tr(slime::ui::t("ui.2ad68491dd4b")));
    });
    QAction* aOpenLogDir = m_menuTools->addAction(slime::ui::t("ui.e153b1be0e3e"));
    connect(aOpenLogDir, &QAction::triggered, this, [this]() {
        const auto dir = appDirPath() / "logs";
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        QDesktopServices::openUrl(QUrl::fromLocalFile(QString::fromStdWString(dir.wstring())));
        setStatus(slime::ui::tr(slime::ui::t("ui.27af72f30925")));
    });
    // v3.5.2（任务 1）：挂机点（环形覆盖）—— 按 1/16 区块精度给出「站哪里刷怪面积最大」
    // v3.17.2: 按用户要求移除「挂机点（环形覆盖）」与「独立地图窗口」两个
    // Tools 菜单入口；地图预览开关仍保留。核心算法与命令终端入口不变。
    QAction* aMap = m_menuTools->addAction(slime::ui::t("ui.f9524bdc88f1"));
    aMap->setShortcut(QKeySequence(QStringLiteral("Ctrl+M")));
    connect(aMap, &QAction::triggered, this, [this]() { toggleMapPanel(); });
    m_menuTools->addSeparator();
    // v3.3.5 Bug 5：日志菜单项动态切换「启用日志…/关闭日志」
    m_actLogToggle = m_menuTools->addAction(slime::ui::t("ui.80005af43eec"));
    connect(m_actLogToggle, &QAction::triggered, this, &MainWindow::toggleLogging);
    updateLogMenuText();

    // ---- 帮助(H) ----
    m_menuHelp = bar->addMenu(slime::ui::t("ui.15d7a578f420"));
    QAction* aHelp = m_menuHelp->addAction(slime::ui::t("ui.e63e0a783b7d"));
    aHelp->setShortcut(QKeySequence(QStringLiteral("F1")));
    connect(aHelp, &QAction::triggered, this, [this]() { showHelpDialog(this); });
    QAction* aUpdate = m_menuHelp->addAction(slime::ui::t("ui.60ce2c44f1fb"));
    connect(aUpdate, &QAction::triggered, this, &MainWindow::openReleasePage);
    QAction* aPan = m_menuHelp->addAction(slime::ui::t("ui.c9c4521cd9a9"));
    connect(aPan, &QAction::triggered, this, &MainWindow::openPanPage);
    QAction* aHistory = m_menuHelp->addAction(slime::ui::t("ui.5621bcb3e578"));
    connect(aHistory, &QAction::triggered, this, []() {
        QDesktopServices::openUrl(QUrl(QStringLiteral(
            "https://github.com/PillerBean/SlimeFinder/wiki/Version-Index")));
    });
    QAction* aContact = m_menuHelp->addAction(slime::ui::t("ui.152d3db75889"));
    connect(aContact, &QAction::triggered, this, &MainWindow::showContact);
    // v3.7.5（用户要求）：鸣谢名单
    QAction* aCredits = m_menuHelp->addAction(slime::ui::t("ui.c5583bc7e151"));
    connect(aCredits, &QAction::triggered, this, &MainWindow::showCredits);
    QAction* aTelemetry = m_menuHelp->addAction(slime::ui::t("ui.6034809d2f3b"));
    connect(aTelemetry, &QAction::triggered, this, &MainWindow::showTelemetryDialog);
    QAction* aAbout = m_menuHelp->addAction(slime::ui::t("ui.bed172efc953"));
    connect(aAbout, &QAction::triggered, this, &MainWindow::showAboutDialog);
}

void MainWindow::buildToolBar()
{
    m_toolBar = addToolBar(slime::ui::t("ui.7ab2f460553b")); // QMainWindow 原生工具栏
    m_toolBar->setMovable(false);
    m_toolBar->setToolButtonStyle(Qt::ToolButtonTextOnly);

    // v3.3.6（任务书 Bug 3）：设置入口移到工具栏，位于「开始搜索」左侧，形式为「文字 + 图标」
    // v3.4.2：工具栏不再创建「设置」按钮 —— 设置入口 = 左导航第 3 项（设置页，立即生效）。
    // 注意：旧实现虽然删掉了 addWidget，但仍以 m_toolBar 为父创建按钮 ⇒ QToolBar 会把它
    // 摆在最左上角（用户实测「设置按钮依旧存在」），因此这里连创建一起删除。
    m_w->settings = nullptr;
    // v3.4.1：工具栏不再放「设置」按钮（改由左导航「设置」页进入）

    m_w->start = new QPushButton(slime::ui::t("ui.8fdc065eda03"), m_toolBar);
    m_w->start->setDefault(true);
    m_w->cancel = new QPushButton(slime::ui::t("ui.4d0b4688c787"), m_toolBar);
    m_w->cancel->setEnabled(false);
    m_toolBar->addWidget(m_w->start);
    m_toolBar->addWidget(m_w->cancel);
    m_toolBar->addSeparator();
    QAction* aImport = nullptr; // v3.4.1：导入缓存移出工具栏（见搜索页「缓存管理」卡片与设置页「缓存」）
    QAction* aClear = nullptr; // v3.4.1：清除缓存移出工具栏
    QAction* aHelp = m_toolBar->addAction(slime::ui::t("ui.adf465ebf0e6"));
    connect(aHelp, &QAction::triggered, this, [this]() { showHelpDialog(this); });


    // 更新提醒徽章（任务书 3.3）：仅在超过 30 天时显示
    // v3.3.6（任务书 4.7）：配色由 ThemeManager 的 QSS（#updateBadge）按主题提供
    m_updateBadge = new QLabel(m_toolBar);
    m_updateBadge->setObjectName(QStringLiteral("updateBadge"));
    m_updateBadge->setVisible(false);
    m_updateBadge->setCursor(Qt::PointingHandCursor);
    // v3.5.29：纯文本时 linkActivated 永远不会触发（看似能点其实没用）——改成真链接
    m_updateBadge->setTextFormat(Qt::RichText);
    m_updateBadge->setTextInteractionFlags(Qt::LinksAccessibleByMouse);
    m_toolBar->addWidget(m_updateBadge);
    m_toolBar->addSeparator();
    // 把工具栏剩余的宽度让给徽章
    auto* spacer = new QWidget(m_toolBar);
    spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    m_toolBarSpacerAction = m_toolBar->addWidget(spacer);   // v3.5.28：状态面板插在它前面
}

// ============================================================================
// v3.3.4（任务书 3）：更新提醒（本地时间，不联网）
// ============================================================================
QString MainWindow::releasePageUrl() const
{
    return QStringLiteral("https://wwben.lanzoul.com/b01d77eebe");
}

void MainWindow::openReleasePage()
{
    // v3.10.12.10：检查更新改为「GitHub Releases + 镜像加速 + 网盘备用」对话框。
    // 自检模式（m_uiQuiet）下不联网、不弹窗，仅记录状态供自动化断言。
    m_updateBrowserOpened = false;
    if (m_uiQuiet) {
        addFeedback(2, slime::ui::tr(slime::ui::t("ui.6ec2519b3ed5")));
        setStatus(slime::ui::tr(slime::ui::t("ui.7cdc436f3b39")));
        return;
    }
    UpdateDialog dlg(this);
    dlg.exec();
    m_updateBrowserOpened = dlg.browserOpened();
    addFeedback(2, slime::ui::tr(slime::ui::t("ui.bdfe8381dda7")));
}

// v3.10.12.10：网盘源保留为国内手动备用入口（不做自动更新适配）
void MainWindow::openPanPage()
{
    const QString url = releasePageUrl();
    m_updateBrowserOpened = false;
    if (m_uiQuiet) {
        addFeedback(2, slime::ui::tr(slime::ui::t("ui.b70943cd2d9c")).arg(url));
        setStatus(slime::ui::tr(slime::ui::t("ui.7182774d682a")));
        return;
    }
    QMessageBox box(this);
    box.setWindowTitle(slime::ui::t("ui.c9c4521cd9a9"));
    box.setTextFormat(Qt::PlainText);
    box.setText(slime::ui::t("ui.de497048ef89")
                    .arg(url));
    QPushButton* openBtn = box.addButton(slime::ui::t("ui.3f550f3594a5"), QMessageBox::AcceptRole);
    QPushButton* copyBtn = box.addButton(slime::ui::t("ui.abb22bd95c4a"), QMessageBox::ActionRole);
    box.addButton(slime::ui::t("ui.4d0b4688c787"), QMessageBox::RejectRole);
    box.setDefaultButton(openBtn);
    box.exec();
    if (box.clickedButton() == copyBtn) {
        QApplication::clipboard()->setText(url);
        addFeedback(2, slime::ui::tr(slime::ui::t("ui.de46b29e9f7d")));
        setStatus(slime::ui::tr(slime::ui::t("ui.bbe551e5d698")));
        return;
    }
    if (box.clickedButton() != openBtn) {
        setStatus(slime::ui::tr(slime::ui::t("ui.c5cac2c33c72")));
        return;
    }
    m_updateBrowserOpened = true;
    QDesktopServices::openUrl(QUrl(url));
    addFeedback(2, slime::ui::tr(slime::ui::t("ui.b415f1c02466")));
    setStatus(slime::ui::tr(slime::ui::t("ui.b415f1c02466")));
    slime::LogBus::info("打开网盘下载页: " + url.toStdString());
}

// ============================================================================
// v3.3.5（优化 5）：程序设置（五标签页模态对话框）+ 与主界面共享 config.json
// ============================================================================
#include "MainWindowSettingsUi.inc"
#include "MainWindowRingMap.inc"
