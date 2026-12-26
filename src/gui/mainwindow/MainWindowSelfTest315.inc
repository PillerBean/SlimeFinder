// v3.15.0：新模式 GUI 自检（图案搜索 / 农场搜索 / 单人 / 多人）。
// 旧方形密度自检保留在 MainWindowSelfTest.inc，仅 SLIME_LEGACY_SELFTEST=1 时运行。

namespace {
// v3.15.4（GPU 开关审计自检）：计数用假 GPU 适配器 —— 不接触 OpenCL，只统计「有没有人调用 GPU」。
// 所有能力接口返回 false（调用方按既有逻辑回退 CPU，搜索结果仍正确），从而可以在无显卡机器上
// 断言：主开关关闭 ⇒ 调用次数必须为 0；主开关打开且「可用」⇒ 对应路径至少被调用一次。
class SelftestCountingGpuScan final : public slime::GpuScan {
public:
    mutable std::atomic<int> calls{ 0 };
    bool available() const noexcept override { return true; }
    bool annulusCoverage(const slime::AnnulusCoverageRequest&, std::vector<int>&,
                         std::string*) const override
    {
        calls.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    bool scanRect(slime::Version, int64_t, int, int, int, int, std::vector<uint8_t>&,
                  std::string*) const override
    {
        calls.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    bool scanRectWords(slime::Version, int64_t, int, int, int, int, std::vector<uint64_t>&,
                       std::string*) const override
    {
        calls.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    bool windowScores(const slime::WindowScoreParams&, std::vector<int64_t>&,
                      std::string*) const override
    {
        calls.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    bool matchPattern(const slime::PatternMatchParams&, const std::atomic<bool>&,
                      std::vector<slime::MatchResult>&, std::string*) const override
    {
        calls.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    bool prescanSeeds(const slime::PrescanParams&, const std::atomic<bool>&,
                      std::vector<slime::PrescanSeed>&, std::string*) const override
    {
        calls.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    std::string deviceName() const override { return "SELFTEST-FAKE-GPU"; }
    uint64_t globalMemBytes() const noexcept override { return 256ull * 1024 * 1024; }
    uint32_t computeUnits() const noexcept override { return 4; }
};
} // namespace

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
    // v3.15.4（小数输入回归）：模拟用户在 QDoubleSpinBox 里键入文本并回车/失焦提交。
    // 只使用公开 API（QLineEdit 是 spin box 的子控件，interpretText() 为公开槽），
    // 以便断言「键入 1.01/1.25/2.34」这类第二位小数输入。
    const auto typedSpinValue = [](QDoubleSpinBox* spin, const char* text) -> double {
        if (!spin) return 0.0;
        if (auto* le = spin->findChild<QLineEdit*>()) le->setText(QString::fromLatin1(text));
        spin->interpretText();
        return spin->value();
    };
    showPage(kPageSearch);
    if (m_w->javaRadio) m_w->javaRadio->setChecked(true);
    onVersionChanged();
    if (m_w->seedEdit) m_w->seedEdit->setText(QStringLiteral("12345"));
    if (m_w->multiCenterX) m_w->multiCenterX->setValue(0);
    if (m_w->multiCenterZ) m_w->multiCenterZ->setValue(0);
    // v3.15.2：输入单位 = 主世界区块 / 地狱格 / 小时；这里用「16 区块 = 256 方块、
    // 8 地狱格 = 64 方块、0.5 小时」的等价配置，搜索规模与旧自检一致。
    if (m_w->multiSearchHalf) m_w->multiSearchHalf->setValue(16);   // 16 区块 = 256 方块
    if (m_w->multiScatterHalf) m_w->multiScatterHalf->setValue(8);  // 8 地狱格 = 64 方块
    if (m_w->multiPortalCount) m_w->multiPortalCount->setValue(2);
    if (m_w->multiInfiniteTime) m_w->multiInfiniteTime->setChecked(false);
    if (m_w->multiTimeHours) m_w->multiTimeHours->setValue(0.5);
    // v3.15.3：先让构造阶段排队的「GPU 已启用则启动检测」定时器执行，保证下面的断言
    // 针对真实启动状态（GPU 禁用时必须是「未启用」，不能是旧的「未检测」文案）。
    QCoreApplication::processEvents(QEventLoop::AllEvents, 100);
    // v3.15.3（可选 GPU 自检）：SLIME_UI315_GPU=1 时启用 GPU 并自动检测，后续精确档真实搜索
    // 会断言 gpuUsed/gpuScoreUsed。无 GPU/未开启该环境变量时优雅跳过（不接触 OpenCL）。
    const bool selftestGpuWanted = qEnvironmentVariableIntValue("SLIME_UI315_GPU") == 1;
    if (selftestGpuWanted && m_w->gpuCheck) {
        if (!m_w->gpuCheck->isChecked()) m_w->gpuCheck->setChecked(true);   // 勾选即触发检测
        ensureGpuScanOnce(m_gpuProbeDone && !m_gpuAvailable);
        updateGpuStatusUi();
        const QString st = m_w->gpuStatus ? m_w->gpuStatus->text() : QString();
        check(!st.contains(QStringLiteral("未检测")),
              "GPU 自检：已启用并检测后状态不再是「未检测」");
        check(m_gpuProbeDone, "GPU 自检：已启用时完成可用性检测");
        std::fprintf(stderr, "[UI315] gpu-enable: requested=1 available=%d status='%s'\n",
                     m_gpuAvailable ? 1 : 0, st.toUtf8().constData());
    }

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
              m_w->multiPortalCount && m_w->multiTimeHours && m_w->multiInfiniteTime,
          "多人：搜索中心/大小/K/时间预算控件存在");
    // v3.15.2（UI 需求 2）：控件单位与名称（主世界区块 / 地狱格 / 小时）。
    check(m_w->multiTimeHours && m_w->multiTimeHours->decimals() >= 1,
          "多人：时间预算为支持小数的小时输入框（QDoubleSpinBox）");
    check(m_w->multiSearchHalf && m_w->multiSearchHalf->maximum() >= 1000000,
          "多人：搜索范围输入单位为区块（上限 1,875,000 区块 = 30M 方块）");
    check(m_w->multiScatterHalf && m_w->multiScatterHalf->maximum() >= 3000000,
          "多人：收集范围输入单位为地狱格（上限 3,750,000 格 = 30M 方块）");
    {
        int unitOverworld = 0;
        int unitNether = 0;
        int unitHours = 0;
        int unitCount = 0;
        int labelCenter = 0;
        int labelSearch = 0;
        int labelCollect = 0;
        int labelPortalCount = 0;
        if (m_w->multiFarmPanel) {
            for (QLabel* l : m_w->multiFarmPanel->findChildren<QLabel*>()) {
                if (!l) continue;
                if (l->text() == slime::ui::t("ui.multiFarm.unit.overworldChunks")) ++unitOverworld;
                else if (l->text() == slime::ui::t("ui.multiFarm.unit.netherBlocks")) ++unitNether;
                else if (l->text() == slime::ui::t("ui.multiFarm.unit.hours")) ++unitHours;
                else if (l->text() == slime::ui::t("ui.multiFarm.unit.count")) ++unitCount;
                if (l->text() == slime::ui::t("ui.multiFarm.center")) ++labelCenter;
                if (l->text() == slime::ui::t("ui.multiFarm.searchHalf")) ++labelSearch;
                if (l->text() == slime::ui::t("ui.multiFarm.scatterHalf")) ++labelCollect;
                if (l->text() == slime::ui::t("ui.multiFarm.count")) ++labelPortalCount;
            }
        }
        check(unitOverworld >= 2, "多人：中心/搜索范围单位为「主世界 / 区块」");
        check(unitNether >= 1, "多人：收集范围单位为「地狱 / 格」");
        check(unitHours >= 1, "多人：时间预算单位为「小时」");
        check(unitCount >= 1, "多人：K 带「个」单位");
        check(labelCenter == 1, "多人：名称「搜索中心 X/Z」");
        check(labelSearch == 1, "多人：名称「搜索范围」");
        check(labelCollect == 1, "多人：名称「收集范围」");
        check(labelPortalCount == 1, "多人：名称「收集所用地狱门数」");
    }
    // v3.15.2（sim-upper）：「模拟上界」分组控件、q 默认/范围/精度、徽标与「模拟上界」措辞。
    {
        check(m_w->multiSimGroup != nullptr && m_w->multiSimQ != nullptr,
              "模拟上界：分组与 q 输入存在");
        check(m_w->multiSimUpper && m_w->multiSimRatio && m_w->multiSimRatioBar &&
                  m_w->multiSimPrevious && m_w->multiSimGap && m_w->multiSimWarning &&
                  m_w->multiSimModel,
              "模拟上界：面板行控件齐全");
        if (m_w->multiSimGroup) {
            check(m_w->multiSimGroup->title().contains(QStringLiteral("模拟上界")),
                  "模拟上界：分组标题使用「模拟上界」措辞");
            check(m_w->multiSimGroup->title().contains(QStringLiteral("未标定")),
                  "模拟上界：分组标题带「模拟 · 未标定」徽标");
        }
        if (m_w->multiSimQ) {
            check(std::fabs(m_w->multiSimQ->value() - 5.00) < 1e-9,
                  "模拟上界：q 默认为 5.00%");
            check(std::fabs(m_w->multiSimQ->minimum() - 0.10) < 1e-9 &&
                      std::fabs(m_w->multiSimQ->maximum() - 25.00) < 1e-9,
                  "模拟上界：q 范围 0.1%~25%");
            check(m_w->multiSimQ->decimals() == 2, "模拟上界：q 保留 2 位小数");
            check(m_w->multiSimQ->suffix().contains(QStringLiteral("%")),
                  "模拟上界：q 带 % 后缀");
            check(m_w->multiSimQ->toolTip().contains(QStringLiteral("模拟上界")) &&
                      m_w->multiSimQ->toolTip().contains(QStringLiteral("不是严格数学上界")),
                  "模拟上界：q tooltip 说明统计模拟参考口径");
        }
        if (m_w->multiSimModel) {
            check(m_w->multiSimModel->text().contains(QStringLiteral("模拟")),
                  "模拟上界：模型徽标文案带「模拟」");
            check(m_w->multiSimModel->text().contains(QStringLiteral("未标定")),
                  "模拟上界：模型徽标标明「未标定」");
        }
        // q 行标签必须写完整的「模拟上界存在概率」。
        int qLabelCount = 0;
        if (m_w->multiSimGroup) {
            for (QLabel* l : m_w->multiSimGroup->findChildren<QLabel*>()) {
                if (l && l->text() == slime::ui::t("ui.multiFarm.sim.q")) ++qLabelCount;
            }
        }
        check(qLabelCount == 1, "模拟上界：q 行标签为「模拟上界存在概率」");
        // 面板内所有出现「上界」的文案必须是「模拟上界」，不允许单独出现「上界」。
        bool wordingOk = true;
        if (m_w->multiSimGroup) {
            for (QLabel* l : m_w->multiSimGroup->findChildren<QLabel*>()) {
                if (!l) continue;
                const QString text = l->text();
                if (!text.contains(QStringLiteral("上界"))) continue;
                if (!text.contains(QStringLiteral("模拟上界"))) wordingOk = false;
            }
        }
        check(wordingOk, "模拟上界：面板文案只使用「模拟上界」，不出现裸「上界」");
        resetMultiFarmSimulationForSearch(2401, 0.05);
        check(m_w->multiSimUpper && m_w->multiSimUpper->text().contains(QStringLiteral("—")),
              "模拟上界：无统计时模拟上界显示 —");
        check(m_w->multiSimRatio && m_w->multiSimRatio->text().contains(QStringLiteral("—")),
              "模拟上界：无统计时比值显示 —");
        invalidateMultiFarmSimulation();
    }
    updateStartEnabled();
    check(m_w->start && m_w->start->isEnabled(), "多人：合法输入开始可用");
    if (m_w->multiPortalCount) m_w->multiPortalCount->setValue(100000);
    updateStartEnabled();
    check(m_w->start && !m_w->start->isEnabled(), "多人：非法 K 开始禁用");
    if (m_w->multiPortalCount) m_w->multiPortalCount->setValue(2);
    updateStartEnabled();
    // 输入单位换算校验：搜索范围（区块）→ 收集范围上限（地狱格 ×2），越界会被自动收窄。
    if (m_w->multiSearchHalf && m_w->multiScatterHalf) {
        m_w->multiSearchHalf->setValue(10);          // 10 区块 = 160 方块
        m_w->multiScatterHalf->setValue(200);        // 200 地狱格 = 1600 方块 > 160 → 应被收窄到 20
        check(m_w->multiScatterHalf->value() == 20,
              "多人：收集范围（地狱格）不得超过搜索范围（区块×2）");
        m_w->multiSearchHalf->setValue(16);
        m_w->multiScatterHalf->setValue(8);
        updateStartEnabled();
    }
    // v3.15.2（审计修复回归）：收集范围很大时 lattice² 超过 32 位；原 int 溢出（有符号 UB）
    // 会把合法输入误判成「K 过多」而禁用开始按钮。改用 64 位后该输入应通过 K 校验。
    // 注：该配置的搜索本身不可行（快速档会显式报 scatter too large；精确档内存不足），
    // 这里只断言输入校验不再被整数溢出污染。
    if (m_w->multiSearchHalf && m_w->multiScatterHalf && m_w->multiPortalCount &&
        m_w->multiTimeHours) {
        m_w->multiSearchHalf->setValue(20000);     // 20000 主世界区块 = 320000 方块
        m_w->multiScatterHalf->setValue(25000);    // 25000 地狱格 = 200000 方块（≤ 搜索范围）
        m_w->multiPortalCount->setValue(4);
        updateStartEnabled();
        check(m_w->start && m_w->start->isEnabled(),
              "多人：大收集范围不被点阵校验误判（lattice² 32 位溢出回归）");
        m_w->multiSearchHalf->setValue(16);
        m_w->multiScatterHalf->setValue(8);
        m_w->multiPortalCount->setValue(2);
        updateStartEnabled();
    }

    // v3.15.5（AFK 最小玩家数覆盖）：Java 1.18+ 版本门槛 —— 搜索入口直接拒绝（不启动线程、
    // 不消耗时间预算），开始按钮禁用且 tooltip 说明原因；切回 1.18+ 后恢复可用。
    if (m_w->mapVersionCombo) {
        int old118Idx = -1;
        int new118Idx = -1;
        const auto& versions = slime::javaVersionOptions();
        for (size_t i = 0; i < versions.size(); ++i) {
            const QString label = QString::fromUtf8(versions[i].label);
            if (label == QLatin1String("1.17.1")) old118Idx = static_cast<int>(i);
            else if (label == QLatin1String("1.18.2")) new118Idx = static_cast<int>(i);
        }
        check(old118Idx >= 0 && new118Idx >= 0, "版本门槛：版本表包含 1.17.1 / 1.18.2");
        if (old118Idx >= 0) {
            const int keepIdx = m_w->mapVersionCombo->currentIndex();
            m_w->mapVersionCombo->setCurrentIndex(old118Idx);
            QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
            check(m_mapJavaVersionId == versions[static_cast<size_t>(old118Idx)].id,
                  "版本门槛：选择 1.17.1 后地图版本 id 同步");
            check(m_w->shapeSquareRadio && !m_w->shapeSquareRadio->isEnabled(),
                  "版本门槛：Java<1.18 时多人农场选项禁用");
            check(m_w->shapeRingRadio && m_w->shapeRingRadio->isChecked(),
                  "版本门槛：Java<1.18 时自动回退单人农场");
            check(m_w->start && m_w->start->isEnabled(),
                  "版本门槛：旧版 Java 单人农场仍可开始");
            check(m_w->shapeSquareRadio && m_w->shapeSquareRadio->toolTip().contains(QStringLiteral("1.18+")),
                  "版本门槛：多人农场 tooltip 说明需要 Java 1.18+");
            const int streamLinesBeforeGate = m_progressStream ? m_progressStream->lineCount() : 0;
            const int progressBeforeGate = m_w->progress ? m_w->progress->value() : 0;
            runMultiFarmSearch();   // 入口应直接拒绝：不启动线程、不消耗预算
            check(!m_multiFarmSearching, "版本门槛：Java<1.18 时搜索入口直接拒绝");
            check(!m_multiThread.joinable(), "版本门槛：拒绝路径不启动后台线程");
            check(!m_progressStream || m_progressStream->lineCount() == streamLinesBeforeGate,
                  "版本门槛：拒绝路径不写过程流水（未开始消耗预算）");
            check(!m_w->progress || m_w->progress->value() == progressBeforeGate,
                  "版本门槛：拒绝路径不推进进度条");
            check(m_w->progressInfo && m_w->progressInfo->text() !=
                                           slime::ui::t("ui.multiFarm.preparing"),
                  "版本门槛：拒绝路径不进入「准备搜索」状态");
            m_w->mapVersionCombo->setCurrentIndex(keepIdx);
            QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
            check(m_w->shapeSquareRadio && m_w->shapeSquareRadio->isEnabled(),
                  "版本门槛：恢复 1.18+ 后多人农场选项可用");
            check(m_w->start && m_w->start->isEnabled(), "版本门槛：恢复 1.18+ 后开始按钮可用");
            // 核心兜底：绕过 GUI 直接把低版本 id 传给核心，也必须拒绝（不启动工作）。
            {
                slime::MultiFarmOptions bad;
                bad.version = slime::Version::Java;
                bad.javaVersionId = versions[static_cast<size_t>(old118Idx)].id;
                bad.seed = 12345;
                bad.centerX = 0;
                bad.centerZ = 0;
                bad.searchHalf = 256;
                bad.scatterHalf = 64;
                bad.portalCount = 2;
                bad.timeBudgetMs = 0;
                bad.isSlimeChunk = [](int, int) { return true; };
                bad.chunkWeight = [](int, int) { return 1.0; };
                const slime::MultiFarmResult gate = slime::planMultiFarm(bad);
                check(!gate.ok, "版本门槛：核心兜底拒绝 Java<1.18（不消耗预算）");
                check(gate.error.find("1.18+") != std::string::npos,
                      "版本门槛：核心错误信息说明需要 Java 1.18+");
            }
        }
    }

    // v3.15.6.0：低版本 + 单人/多人切换时的开始按钮状态（用户回归）
    if (m_w->mapVersionCombo && m_w->shapeRingRadio && m_w->shapeSquareRadio) {
        int oldIdx = -1;
        const auto& versions = slime::javaVersionOptions();
        for (size_t i = 0; i < versions.size(); ++i) {
            if (QString::fromUtf8(versions[i].label) == QLatin1String("1.17.1")) {
                oldIdx = static_cast<int>(i);
                break;
            }
        }
        if (oldIdx >= 0) {
            const int keepIdx = m_w->mapVersionCombo->currentIndex();
            m_w->shapeRingRadio->setChecked(true);
            QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
            m_w->mapVersionCombo->setCurrentIndex(oldIdx);
            QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
            check(m_w->shapeSquareRadio && !m_w->shapeSquareRadio->isEnabled(),
                  "版本门槛：低版本切到多人农场后选项禁用");
            check(m_w->shapeRingRadio && m_w->shapeRingRadio->isChecked(),
                  "版本门槛：低版本切到多人农场后回退单人农场");
            m_w->mapVersionCombo->setCurrentIndex(keepIdx);
            QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
            check(m_w->start && m_w->start->isEnabled(),
                  "版本门槛：多人农场切回 1.18+ 后开始按钮自动恢复");
            std::printf("[UI315] version-gate: auto_update=1\n");
        }
    }
    // v3.15.6.1：多人农场只在 Java 1.18+ 可选；基岩版自动禁用并回退单人农场
    if (m_w->bedrockRadio && m_w->javaRadio && m_w->shapeSquareRadio && m_w->shapeRingRadio) {
        m_w->bedrockRadio->setChecked(true);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
        check(!m_w->shapeSquareRadio->isEnabled(), "多人农场可选性：基岩版时禁用");
        check(m_w->shapeRingRadio->isChecked(), "多人农场可选性：基岩版时回退单人农场");
        m_w->javaRadio->setChecked(true);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
        check(m_w->shapeSquareRadio->isEnabled(), "多人农场可选性：Java 1.18+ 时恢复可选");
        std::printf("[UI315] multi-farm-availability: bedrock_disabled=1 java_enabled=1\n");
    }

    // v3.15.6.0：改种子清空旧结果状态（地图预览随 clearResultsForNewSearch 清除）
    if (m_w->seedEdit) {
        m_hasLastOutcome = true;
        m_w->seedEdit->setText(QStringLiteral("987654321"));
        QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
        check(!m_hasLastOutcome, "输入变化：改种子后旧结果已清除");
        m_w->seedEdit->setText(QStringLiteral("12345"));
        QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
    }

    // 4.5) 单人农场（原环形搜索）仍可用
    if (m_w->shapeRingRadio) m_w->shapeRingRadio->setChecked(true);
    updateSearchShapeEnabled();
    if (m_w->seedEdit) m_w->seedEdit->setText(QStringLiteral("12345"));
    if (m_w->minX) m_w->minX->setValue(-20);
    if (m_w->maxX) m_w->maxX->setValue(20);
    if (m_w->minZ) m_w->minZ->setValue(-20);
    if (m_w->maxZ) m_w->maxZ->setValue(20);
    if (m_w->targetCount) m_w->targetCount->setValue(1);
    // v3.15.6.1：小范围随机撒点可能刚好 0 覆盖；固定最低密度为 0，避免自检受随机性影响。
    if (m_w->minCoverage) m_w->minCoverage->setValue(0.0);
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
    // v3.15.2：区块/地狱格/小时单位下的等价搜索参数（内部 256/64 方块）。
    if (m_w->multiCenterX) m_w->multiCenterX->setValue(1);    // 1 主世界区块 = 16 方块
    if (m_w->multiCenterZ) m_w->multiCenterZ->setValue(-1);   // -1 主世界区块 = -16 方块
    if (m_w->multiSearchHalf) m_w->multiSearchHalf->setValue(16);   // 16 区块
    if (m_w->multiScatterHalf) m_w->multiScatterHalf->setValue(8);  // 8 地狱格
    if (m_w->multiPortalCount) m_w->multiPortalCount->setValue(2);
    if (m_w->multiInfiniteTime) m_w->multiInfiniteTime->setChecked(false);
    if (m_w->multiTimeHours) m_w->multiTimeHours->setValue(1.25);   // 小数小时（1.25 h）
    updateStartEnabled();
    const int streamLinesBefore = m_progressStream ? m_progressStream->lineCount() : 0;
    runMultiFarmSearch();
    bool finished = false;
    for (int waited = 0; waited < 60000; waited += 25) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        if (!m_multiFarmSearching) { finished = true; break; }
        QThread::msleep(10);
    }
    check(finished, "多人：后台搜索结束");
    check(!m_multiPlans.empty(), "多人：至少一个已知最优结果");
    // v3.15.3（用户反馈：GPU 已启用但多人农场没用上）：精确档真实搜索的 GPU 使用断言。
    //   GPU 启用 + 可用：位图预取与窗口加权评分都必须实际走 GPU；无 GPU 时跳过（不误报失败）。
    {
        const bool gpuEnabledNow = m_w->gpuCheck && m_w->gpuCheck->isChecked();
        const int modeIdx = m_w->multiMode ? m_w->multiMode->currentData().toInt() : 0;
        std::fprintf(stderr,
                     "[UI315] multi-gpu: requested=%d used=%d score=%d tier=%s bitmap_cells=%lld "
                     "score_candidates=%lld skip='%s'\n",
                     m_lastMultiGpuRequested ? 1 : 0, m_lastMultiGpuUsed ? 1 : 0,
                     m_lastMultiGpuScoreUsed ? 1 : 0, m_lastMultiGpuTierFast ? "fast" : "exact",
                     static_cast<long long>(m_lastMultiGpuBitmapCells),
                     static_cast<long long>(m_lastMultiGpuScoreCandidates),
                     m_lastMultiGpuSkipReason.toUtf8().constData());
        if (gpuEnabledNow && m_gpuAvailable && modeIdx == 0) {
            check(m_lastMultiGpuRequested, "多人：GPU 启用且可用时精确档注入 GpuScan");
            check(m_lastMultiGpuUsed, "多人：GPU 启用且可用时精确档使用 GPU 位图预取");
            check(m_lastMultiGpuScoreUsed, "多人：GPU 启用且可用时精确档使用 GPU 窗口加权评分");
            const QString gpuReport = m_w->resultView ? m_w->resultView->toPlainText() : QString();
            check(gpuReport.contains(QStringLiteral("GPU：")), "多人：GPU 实际使用时结果文本有 GPU 行");
        } else {
            std::fprintf(stderr, "[UI315] multi-gpu SKIP (enabled=%d available=%d mode=%d)\n",
                         gpuEnabledNow ? 1 : 0, m_gpuAvailable ? 1 : 0, modeIdx);
        }
    }
    // 5.1) 输入单位换算 + 并集边界（地图覆盖层）验证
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
        const QString report = m_w->resultView ? m_w->resultView->toPlainText() : QString();
        check(report.contains(QStringLiteral("收集传送门")), "多人：结果文本包含传送门组");
        check(report.contains(QStringLiteral("挂机点")), "多人：结果文本包含挂机点组");
        check(report.contains(QStringLiteral("地狱格")) && report.contains(QStringLiteral("方块")),
              "多人：结果文本标注地狱格/方块单位");
        check(report.contains(QStringLiteral("K：2")), "多人：结果文本包含收集所用地狱门数 K");
        // v3.15.5（AFK 最小玩家数覆盖，Java 1.18+ 锁定几何）：
        // 农场平台层（目标格所在层）Y=-63（世界最低层 -64 + 1）；全部假人固定 Y=-38（Δ=25>24）。
        check(report.contains(QStringLiteral("Y=-63")), "多人：结果文本标注刷怪平台层 Y=-63");
        check(report.contains(QStringLiteral("Y=-38")), "多人：结果文本标注假人固定高度 Y=-38");
        check(report.contains(QStringLiteral("完整覆盖")) || report.contains(QStringLiteral("覆盖：")),
              "多人：结果文本标注完整覆盖/覆盖统计");
        {
            bool toolsAtFixedY = true;
            for (const auto& t : plan.tools)
                if (t.y != -38) toolsAtFixedY = false;
            check(toolsAtFixedY, "多人：假人 Y 固定为 -38（平台上方 25 格）");
            check(plan.coverage.platformY == -63 && plan.coverage.toolY == -38,
                  "多人：核心返回平台层 Y=-63 / 假人 Y=-38");
            check(plan.coverage.complete, "多人：锁定几何下完整覆盖达成");
            check(plan.coverage.uncoveredBlocks == 0 && plan.coverage.suppressedBlocks == 0,
                  "多人：未覆盖目标格=0 且 24 禁刷违规=0");
        }
        if (m_map) {
            const auto overlay = m_map->multiFarmOverlay();
            check(overlay.active && !overlay.windows.empty(), "多人：地图覆盖层激活");
            // v3.15.2（UI 需求 2）：搜索中心 1 区块 → 16 方块、搜索范围 16 区块 → 半边 256 方块。
            check(overlay.bigRect == QRect(16 - 256, -16 - 256, 512, 512),
                  "多人：搜索中心/搜索范围按「区块→×16 方块」换算进覆盖层");
            const auto& ub = m_map->multiFarmUnionBoundary();
            check(ub.componentCount >= 1 &&
                      ub.componentCount <= static_cast<int>(overlay.windows.size()),
                  "多人：并集边界连通分量数合法");
            check(!ub.boundary.empty(), "多人：并集边界非空");
            long long fillArea = 0;
            for (const QRect& r : ub.fill)
                fillArea += static_cast<long long>(r.width()) * static_cast<long long>(r.height());
            // 独立网格 oracle：并集面积按窗口端点压缩网格逐格统计。
            std::vector<int> gx, gz;
            for (const QRect& w : overlay.windows) {
                gx.push_back(w.left());
                gx.push_back(w.left() + w.width());
                gz.push_back(w.top());
                gz.push_back(w.top() + w.height());
            }
            std::sort(gx.begin(), gx.end());
            gx.erase(std::unique(gx.begin(), gx.end()), gx.end());
            std::sort(gz.begin(), gz.end());
            gz.erase(std::unique(gz.begin(), gz.end()), gz.end());
            const auto covered = [&overlay](double x, double z) {
                for (const QRect& r : overlay.windows) {
                    if (x >= r.left() && x < r.left() + r.width() && z >= r.top() &&
                        z < r.top() + r.height())
                        return true;
                }
                return false;
            };
            long long oracleArea = 0;
            for (size_t xi = 0; xi + 1 < gx.size(); ++xi) {
                for (size_t zi = 0; zi + 1 < gz.size(); ++zi) {
                    const double cx = (gx[xi] + gx[xi + 1]) / 2.0;
                    const double cz = (gz[zi] + gz[zi + 1]) / 2.0;
                    if (covered(cx, cz))
                        oracleArea += static_cast<long long>(gx[xi + 1] - gx[xi]) *
                                      static_cast<long long>(gz[zi + 1] - gz[zi]);
                }
            }
            check(fillArea == oracleArea, "多人：并集填充面积 = 独立网格统计面积");
            // 充分性：每条边界线段两侧覆盖恰好一侧。
            bool eachEdgeSeparates = true;
            for (const auto& seg : ub.boundary) {
                if (seg.x0 == seg.x1) {
                    const double zMid = (seg.z0 + seg.z1) / 2.0;
                    if (covered(seg.x0 - 0.5, zMid) == covered(seg.x0 + 0.5, zMid))
                        eachEdgeSeparates = false;
                } else {
                    const double xMid = (seg.x0 + seg.x1) / 2.0;
                    if (covered(xMid, seg.z0 - 0.5) == covered(xMid, seg.z0 + 0.5))
                        eachEdgeSeparates = false;
                }
            }
            check(eachEdgeSeparates, "多人：每条并集边界线段两侧覆盖恰好一侧（无内部多余线条）");
            // 必要性：压缩网格上所有覆盖变化处都必须被边界线段覆盖（不是仅外接矩形）。
            bool allTransitionsCovered = true;
            const auto hasVertical = [&ub](int x, double z) {
                for (const auto& seg : ub.boundary) {
                    if (seg.x0 == seg.x1 && seg.x0 == x && seg.z0 <= z && z < seg.z1) return true;
                }
                return false;
            };
            const auto hasHorizontal = [&ub](int z, double x) {
                for (const auto& seg : ub.boundary) {
                    if (seg.z0 == seg.z1 && seg.z0 == z && seg.x0 <= x && x < seg.x1) return true;
                }
                return false;
            };
            for (size_t xi = 1; xi + 1 < gx.size(); ++xi) {
                for (size_t zi = 0; zi + 1 < gz.size(); ++zi) {
                    const double cz = (gz[zi] + gz[zi + 1]) / 2.0;
                    if (covered(gx[xi] - 0.5, cz) != covered(gx[xi] + 0.5, cz) &&
                        !hasVertical(gx[xi], cz))
                        allTransitionsCovered = false;
                }
            }
            for (size_t zi = 1; zi + 1 < gz.size(); ++zi) {
                for (size_t xi = 0; xi + 1 < gx.size(); ++xi) {
                    const double cx = (gx[xi] + gx[xi + 1]) / 2.0;
                    if (covered(cx, gz[zi] - 0.5) != covered(cx, gz[zi] + 0.5) &&
                        !hasHorizontal(gz[zi], cx))
                        allTransitionsCovered = false;
                }
            }
            check(allTransitionsCovered, "多人：所有覆盖交界处都有边界线段（并集边界完整）");
            std::fprintf(stderr,
                         "[UI315] union-boundary: windows=%zu components=%d segments=%zu "
                         "fillRects=%zu unionArea=%lld\n",
                         overlay.windows.size(), ub.componentCount, ub.boundary.size(),
                         ub.fill.size(), fillArea);
            // 证据截图：真实多人农场覆盖层（只应看到并集外轮廓，不应有窗口内部线条）。
            const QString unionShotDir = qEnvironmentVariable("SLIME_UI315_SHOT_DIR");
            if (!unionShotDir.isEmpty()) {
                QDir().mkpath(unionShotDir);
                // 清掉「请先填写种子」占位提示并同步群系底图，否则地图只截到占位文字。
                if (m_w->seedEdit) m_w->seedEdit->setText(QStringLiteral("0"));
                if (m_mapPanel) m_mapPanel->setVisible(true);
                m_map->setVisible(true);
                updateMapFromForm(true);
                // 截图时关掉群系/史莱姆底图：让「绿色并集边界」在纯色画布上可像素级核对
                // （底图本身也大量偏绿，会让绿色像素统计失焦）。
                const MapPreviewWidget::Layer keepSnapshotLayer = m_map->layer();
                MapPreviewWidget::Layer snapLayer = keepSnapshotLayer;
                snapLayer.showBiome = false;
                snapLayer.showSlime = false;
                snapLayer.showAfk = false;
                snapLayer.showResults = false;
                m_map->setLayer(snapLayer);
                // 再按并集范围定位视图（保证覆盖层完整入镜）。
                QRect unionShotRect;
                for (const QRect& w : overlay.windows) unionShotRect = unionShotRect.united(w);
                if (!unionShotRect.isEmpty()) {
                    const double sx = static_cast<double>((std::max)(200, m_map->width())) /
                                      (std::max)(1, unionShotRect.width()) * 0.82;
                    const double sz = static_cast<double>((std::max)(200, m_map->height())) /
                                      (std::max)(1, unionShotRect.height()) * 0.82;
                    m_map->setView(unionShotRect.center().x() + 0.5,
                                   unionShotRect.center().y() + 0.5,
                                   (std::max)(0.02, (std::min)(sx, sz)));
                }
                m_map->refreshNow();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 300);
                const auto countBoundaryGreen = [](const QImage& img) {
                    int n = 0;
                    for (int y = 0; y < img.height(); y += 2) {
                        for (int x = 0; x < img.width(); x += 2) {
                            const QColor c = img.pixelColor(x, y);
                            if (c.green() > 120 && c.red() < 110 && c.blue() < 120) ++n;
                        }
                    }
                    return n;
                };
                const QPixmap shotPm = m_map->grab();
                const QString path =
                    unionShotDir + QStringLiteral("/ui315_06_multi_union_boundary.png");
                if (shotPm.save(path))
                    std::fprintf(stderr, "[UI315] evidence=%s\n", path.toUtf8().constData());
                const QImage shotImg = shotPm.toImage();
                const int greenPixels = countBoundaryGreen(shotImg);
                check(greenPixels > 300, "多人：地图截图包含足够的绿色并集边界像素");
                std::fprintf(stderr, "[UI315] union-boundary-shot: greenPixels=%d mapSize=%dx%d\n",
                             greenPixels, shotImg.width(), shotImg.height());

                // 合成覆盖层截图（L 形重叠 + 一个不连续窗口）：
                // 能一眼看出「不是外接矩形」且「断开分量各自成环」，并且 L 形凹角内部无多余线条。
                MapPreviewWidget::MultiFarmOverlay synth;
                synth.active = true;
                synth.windows = { QRect(0, 0, 256, 256), QRect(128, 128, 256, 256),
                                  QRect(640, 0, 256, 256) };
                synth.portalCenters = { QPoint(128, 128), QPoint(384, 384) };
                synth.tools = { QPoint(128, 128) };
                m_map->setMultiFarmOverlay(synth);
                const auto& synthUnion = m_map->multiFarmUnionBoundary();
                check(synthUnion.componentCount == 2,
                      "并集截图：L 形 + 分离窗口 = 2 个连通分量");
                check(synthUnion.boundary.size() == 12,
                      "并集截图：L 形 8 边 + 分离矩形 4 边，各分量独立成环");
                m_map->setView(448.0, 192.0, 0.5);
                m_map->refreshNow();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 250);
                const QPixmap synthPm = m_map->grab();
                const QString synthPath =
                    unionShotDir + QStringLiteral("/ui315_07_multi_union_synthetic.png");
                if (synthPm.save(synthPath))
                    std::fprintf(stderr, "[UI315] evidence=%s\n",
                                 synthPath.toUtf8().constData());
                check(countBoundaryGreen(synthPm.toImage()) > 300,
                      "并集截图：合成覆盖层绿色边界像素存在");
                // 还原真实覆盖层与底图开关（后续断言/最终截图使用）。
                m_map->setMultiFarmOverlay(overlay);
                m_map->setLayer(keepSnapshotLayer);
                m_map->refreshNow();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 150);
            }
        } else {
            check(false, "多人：地图控件存在");
        }
    }
    // 5.2) 并集边界几何单测（纯几何、合成矩形；覆盖相邻/重叠/L 形/断开/带洞）。
    {
        using UB = MapPreviewWidget::UnionBoundary;
        const auto fillAreaOf = [](const UB& u) {
            long long area = 0;
            for (const QRect& r : u.fill)
                area += static_cast<long long>(r.width()) * static_cast<long long>(r.height());
            return area;
        };
        // 相邻两个 256×256 窗口 → 512×256 矩形：4 条边、1 个分量、内部无多余线条。
        {
            const std::vector<QRect> ws{ QRect(0, 0, 256, 256), QRect(256, 0, 256, 256) };
            const UB u = MapPreviewWidget::computeUnionBoundary(ws);
            check(u.componentCount == 1, "并集几何：相邻窗口属于同一连通分量");
            check(u.boundary.size() == 4, "并集几何：相邻窗口并集是矩形（4 条边）");
            check(fillAreaOf(u) == 512LL * 256, "并集几何：相邻窗口填充面积正确");
        }
        // 错位重叠 → L 形：8 条边（外包框只有 4 条，能证明不是简单外接矩形）。
        {
            const std::vector<QRect> ws{ QRect(0, 0, 256, 256), QRect(128, 128, 256, 256) };
            const UB u = MapPreviewWidget::computeUnionBoundary(ws);
            check(u.componentCount == 1, "并集几何：重叠窗口属于同一连通分量");
            check(u.boundary.size() == 8, "并集几何：L 形凹角输出 8 条边（非外接矩形）");
            check(fillAreaOf(u) == 2LL * 256 * 256 - 128LL * 128,
                  "并集几何：L 形并集面积扣除重叠部分");
        }
        // 不连续 → 2 个连通分量，各 4 条边（共 8 条）。
        {
            const std::vector<QRect> ws{ QRect(0, 0, 256, 256), QRect(512, 0, 256, 256) };
            const UB u = MapPreviewWidget::computeUnionBoundary(ws);
            check(u.componentCount == 2, "并集几何：不连续窗口拆成 2 个连通分量");
            check(u.boundary.size() == 8, "并集几何：每个断开分量各自成环（4+4 条边）");
            check(fillAreaOf(u) == 2LL * 256 * 256, "并集几何：断开分量面积正确");
        }
        // 3×3 少中心 → 环形：外环 4 + 内环 4 = 8 条边，中心空洞不被填充。
        {
            std::vector<QRect> ws;
            for (int ix = 0; ix < 3; ++ix)
                for (int iz = 0; iz < 3; ++iz) {
                    if (ix == 1 && iz == 1) continue;
                    ws.emplace_back(ix * 256, iz * 256, 256, 256);
                }
            const UB u = MapPreviewWidget::computeUnionBoundary(ws);
            check(u.componentCount == 1, "并集几何：环形窗口属于同一连通分量");
            check(u.boundary.size() == 8, "并集几何：内部空洞单独成环（外 4 + 内 4 条边）");
            check(fillAreaOf(u) == 8LL * 256 * 256, "并集几何：环形并集面积不含中心空洞");
        }
        // v3.15.2（审计）：边/角接触、重复窗口，以及随机矩形集合 vs 独立逐格 oracle。
        {
            // 角接触：两个方形只在一个点相接 → 共线合并后轮廓应为 6 条轴对齐线段。
            const std::vector<QRect> touch{ QRect(0, 0, 256, 256), QRect(256, 256, 256, 256) };
            const UB ut = MapPreviewWidget::computeUnionBoundary(touch);
            check(ut.componentCount == 1, "并集几何：角接触的两窗口属于同一连通分量");
            check(fillAreaOf(ut) == 2LL * 256 * 256, "并集几何：角接触并集面积正确");
            check(ut.boundary.size() == 6, "并集几何：角接触轮廓共线合并为 6 条边");
            // 重复窗口（同一矩形传两次）不得改变边界或把半透明填充叠加两次。
            const std::vector<QRect> dup{ QRect(0, 0, 256, 256), QRect(128, 64, 256, 256),
                                          QRect(0, 0, 256, 256) };
            const std::vector<QRect> one{ QRect(0, 0, 256, 256), QRect(128, 64, 256, 256) };
            const UB uu = MapPreviewWidget::computeUnionBoundary(dup);
            const UB u1 = MapPreviewWidget::computeUnionBoundary(one);
            check(uu.boundary.size() == u1.boundary.size() && fillAreaOf(uu) == fillAreaOf(u1),
                  "并集几何：重复窗口不改变并集边界/填充面积");
        }
        {
            // 随机矩形集合（32 格点阵，覆盖 L 形/重叠/断开/贴边/重复等组合）vs 独立逐格 oracle：
            //   (1) fill 矩形两两不重叠且面积 = 并集逐格面积；
            //   (2) 每条边界线段两侧覆盖恰好一侧（无内部多余线）；
            //   (3) 所有覆盖变化处都必须有边界线段（不丢边、不是外接矩形）。
            const auto coveredBlock = [](const std::vector<QRect>& rs, int bx, int bz) {
                for (const QRect& r : rs) {
                    if (bx >= r.left() && bx < r.left() + r.width() && bz >= r.top() &&
                        bz < r.top() + r.height())
                        return true;
                }
                return false;
            };
            uint32_t rng = 0x9e3779b9u;
            const auto nextRandom = [&rng]() {
                rng ^= rng << 13;
                rng ^= rng >> 17;
                rng ^= rng << 5;
                return rng;
            };
            bool fuzzOk = true;
            int fuzzCases = 0;
            int fuzzSegments = 0;
            for (int iter = 0; iter < 60; ++iter) {
                const int gw = 3 + static_cast<int>(nextRandom() % 6U);   // 3..8 个 32 格
                const int gh = 3 + static_cast<int>(nextRandom() % 6U);
                const int n = 1 + static_cast<int>(nextRandom() % 6U);
                std::vector<QRect> rs;
                rs.reserve(static_cast<size_t>(n));
                for (int i = 0; i < n; ++i) {
                    const int x0 = static_cast<int>(nextRandom() % static_cast<uint32_t>(gw));
                    const int z0 = static_cast<int>(nextRandom() % static_cast<uint32_t>(gh));
                    const int w =
                        1 + static_cast<int>(nextRandom() % static_cast<uint32_t>(gw - x0));
                    const int h =
                        1 + static_cast<int>(nextRandom() % static_cast<uint32_t>(gh - z0));
                    rs.emplace_back(x0 * 32, z0 * 32, w * 32, h * 32);
                }
                const UB u = MapPreviewWidget::computeUnionBoundary(rs);
                ++fuzzCases;
                fuzzSegments += static_cast<int>(u.boundary.size());
                bool fillOk = true;
                for (size_t i = 0; i < u.fill.size(); ++i) {
                    const QRect& a = u.fill[i];
                    if (a.width() <= 0 || a.height() <= 0) fillOk = false;
                    for (size_t j = i + 1; j < u.fill.size(); ++j)
                        if (a.intersects(u.fill[j])) fillOk = false;
                }
                long long oracleArea = 0;
                for (int z = 0; z < gh; ++z)
                    for (int x = 0; x < gw; ++x)
                        if (coveredBlock(rs, x * 32 + 16, z * 32 + 16)) oracleArea += 32LL * 32;
                if (!fillOk || fillAreaOf(u) != oracleArea) fuzzOk = false;
                bool separates = true;
                for (const auto& s : u.boundary) {
                    if (s.x0 == s.x1) {
                        for (int bz = s.z0; bz < s.z1 && separates; ++bz)
                            if (coveredBlock(rs, s.x0 - 1, bz) == coveredBlock(rs, s.x0, bz))
                                separates = false;
                    } else if (s.z0 == s.z1) {
                        for (int bx = s.x0; bx < s.x1 && separates; ++bx)
                            if (coveredBlock(rs, bx, s.z0 - 1) == coveredBlock(rs, bx, s.z0))
                                separates = false;
                    } else {
                        separates = false;   // 必须是轴对齐线段
                    }
                }
                if (!separates) fuzzOk = false;
                bool complete = true;
                for (int z = 0; z < gh && complete; ++z) {
                    for (int x = 1; x <= gw && complete; ++x) {
                        if (coveredBlock(rs, x * 32 - 1, z * 32 + 16) ==
                            coveredBlock(rs, x * 32, z * 32 + 16))
                            continue;
                        bool has = false;
                        for (const auto& s : u.boundary) {
                            if (s.x0 == s.x1 && s.x0 == x * 32 && s.z0 <= z * 32 + 16 &&
                                z * 32 + 16 < s.z1) {
                                has = true;
                                break;
                            }
                        }
                        if (!has) complete = false;
                    }
                }
                for (int x = 0; x < gw && complete; ++x) {
                    for (int z = 1; z <= gh && complete; ++z) {
                        if (coveredBlock(rs, x * 32 + 16, z * 32 - 1) ==
                            coveredBlock(rs, x * 32 + 16, z * 32))
                            continue;
                        bool has = false;
                        for (const auto& s : u.boundary) {
                            if (s.z0 == s.z1 && s.z0 == z * 32 && s.x0 <= x * 32 + 16 &&
                                x * 32 + 16 < s.x1) {
                                has = true;
                                break;
                            }
                        }
                        if (!has) complete = false;
                    }
                }
                if (!complete) fuzzOk = false;
            }
            check(fuzzOk, "并集几何：60 组随机矩形 vs 独立逐格 oracle（面积/边界充分必要/无内部线）");
            std::fprintf(stderr, "[UI315] union-fuzz: cases=%d segments=%d ok=%d\n", fuzzCases,
                         fuzzSegments, fuzzOk ? 1 : 0);
        }
        // 空输入：无边界、无填充。
        {
            const UB u = MapPreviewWidget::computeUnionBoundary({});
            check(u.componentCount == 0 && u.boundary.empty() && u.fill.empty(),
                  "并集几何：空窗口输入安全返回空结果");
        }
    }
    // 5.3) 「过程 · 进度」流水：多人农场运行中/结束后都必须有反馈（UI 需求 3）。
    {
        const int streamAfter = m_progressStream ? m_progressStream->lineCount() : 0;
        const QString streamText = m_progressStream ? m_progressStream->allText() : QString();
        check(streamAfter > streamLinesBefore, "过程·进度：多人农场运行后追加了流水行");
        check(streamText.contains(QStringLiteral("多人农场开始")), "过程·进度：包含开始行");
        check(streamText.contains(QStringLiteral("搜索中")), "过程·进度：包含运行中的进度行");
        check(streamText.contains(QStringLiteral("更新已知最优")), "过程·进度：包含已知最优更新行");
        check(streamText.contains(QStringLiteral("多人农场结束")), "过程·进度：包含结束汇总行");
        check(streamText.contains(QStringLiteral("1.25 小时")),
              "过程·进度：时间预算按小数小时显示（1.25 小时）");
        std::fprintf(stderr, "[UI315] progress-stream: linesBefore=%d linesAfter=%d\n",
                     streamLinesBefore, streamAfter);
    }
    // 5.4) v3.15.2（sim-upper）：「模拟上界」面板/比值/较上次最优/结果文本/流水断言 + 截图证据。
    {
        // 上一步真实搜索（16 区块 / 8 地狱格 / K=2 / 1.25h）结束后应已生成模拟上界。
        check(m_multiSim.has, "模拟上界：多人农场搜索后已生成模拟上界");
        check(m_multiSim.frozen, "模拟上界：本次搜索的模拟上界已冻结");
        check(m_multiSim.sampleCount >= 2, "模拟上界：统计样本数 >= 2");
        check(std::isfinite(m_multiSim.upperScore) && m_multiSim.upperScore > 0.0,
              "模拟上界：模拟上界有限且 > 0");
        check(std::fabs(m_multiSim.q - 0.05) < 1e-12,
              "模拟上界：搜索开始快照 q=5.00%");
        check(m_multiSim.candidateCount > 0, "模拟上界：全区域候选数 > 0");
        const double ratioPct =
            m_multiSim.upperScore > 0.0
                ? static_cast<double>(m_multiSim.currentBestScaled) / 1e9 / m_multiSim.upperScore *
                      100.0
                : 0.0;
        check(std::isfinite(ratioPct) && ratioPct > 0.0, "模拟上界：当前最优/模拟上界 > 0");
        if (m_w->multiSimUpper) {
            check(m_w->multiSimUpper->text().contains(QStringLiteral("模拟上界")) &&
                      !m_w->multiSimUpper->text().contains(QStringLiteral("—")),
                  "模拟上界：面板显示模拟上界数值");
        }
        if (m_w->multiSimRatio) {
            check(m_w->multiSimRatio->text().contains(QStringLiteral("模拟上界")) &&
                      m_w->multiSimRatio->text().contains(QStringLiteral("%")),
                  "模拟上界：面板显示当前最优/模拟上界百分比");
        }
        if (m_w->multiSimRatioBar) {
            const int expectedPermille =
                static_cast<int>(std::llround(std::clamp(ratioPct, 0.0, 100.0) * 10.0));
            check(std::abs(m_w->multiSimRatioBar->value() - expectedPermille) <= 1,
                  "模拟上界：进度条 = 比值（0~100% 钳制）");
        }
        if (m_w->multiSimPrevious) {
            check(m_w->multiSimPrevious->text().contains(QStringLiteral("较上次最优")) &&
                      (m_w->multiSimPrevious->text().contains(QStringLiteral("首次")) ||
                       m_w->multiSimPrevious->text().contains(QStringLiteral("+"))),
                  "模拟上界：面板显示「较上次最优」（首次/提升幅度）");
        }
        if (m_w->multiSimGap) {
            check(m_w->multiSimGap->text().contains(QStringLiteral("剩余差距")),
                  "模拟上界：面板显示剩余差距");
        }
        if (m_w->multiSimWarning) {
            check(m_w->multiSimWarning->isHidden() == (ratioPct <= 100.0),
                  "模拟上界：比值 >100% 时才显示「模拟口径超出，需标定」");
        }
        // 右侧结果文本三行（模拟上界（q=…）/ 当前最优/模拟上界 / 较上次最优）。
        {
            const QString report = m_w->resultView ? m_w->resultView->toPlainText() : QString();
            const QString upperPrefix =
                slime::ui::t("ui.multiFarm.sim.resultUpper")
                    .arg(QStringLiteral("5.00"))
                    .section(QStringLiteral("%2"), 0, 0);
            const QString ratioPrefix =
                slime::ui::t("ui.multiFarm.sim.ratio").section(QStringLiteral("%1"), 0, 0);
            const QString previousPrefix =
                slime::ui::t("ui.multiFarm.sim.previous").section(QStringLiteral("%1"), 0, 0);
            check(report.contains(QStringLiteral("模拟上界（q=5.00%）")),
                  "模拟上界：结果文本标注 q=5.00%");
            check(report.contains(upperPrefix), "模拟上界：结果文本包含模拟上界行");
            check(report.contains(ratioPrefix), "模拟上界：结果文本包含当前最优/模拟上界行");
            check(report.contains(previousPrefix), "模拟上界：结果文本包含较上次最优行");
            check(report.contains(QStringLiteral("模拟模型：参考模型 · 未标定")),
                  "模拟上界：结果文本重复声明未标定口径");
        }
        // 底部「过程 · 进度」流水：新最优/收尾时带比值与提升幅度。
        {
            const QString streamText = m_progressStream ? m_progressStream->allText() : QString();
            const QString simStreamPrefix =
                slime::ui::t("ui.multiFarm.sim.streamBest").section(QStringLiteral("%1"), 0, 0);
            check(streamText.contains(simStreamPrefix),
                  "模拟上界：过程·进度包含模拟上界比值流水行");
        }
        // 证据截图：单独截多人农场左栏（含模拟上界分组），并输出面板关键数值到日志。
        const QString shotDir = qEnvironmentVariable("SLIME_UI315_SHOT_DIR");
        if (!shotDir.isEmpty() && m_w->multiFarmPanel) {
            QDir().mkpath(shotDir);
            QCoreApplication::processEvents(QEventLoop::AllEvents, 120);
            const QString path = shotDir + QStringLiteral("/ui315_08_multi_sim_upper.png");
            if (m_w->multiFarmPanel->grab().save(path))
                std::fprintf(stderr, "[UI315] evidence=%s\n", path.toUtf8().constData());
            const QString fullPath = shotDir + QStringLiteral("/ui315_08b_multi_sim_upper_window.png");
            if (grab().save(fullPath))
                std::fprintf(stderr, "[UI315] evidence=%s\n", fullPath.toUtf8().constData());
        }
        std::fprintf(stderr,
                     "[UI315] sim-upper: q=%.2f%% candidates=%lld samples=%lld mean=%.3f sd=%.3f "
                     "U=%.3f best=%.6f ratio=%.4f improvement='%s' warning=%d\n",
                     m_multiSim.q * 100.0, static_cast<long long>(m_multiSim.candidateCount),
                     static_cast<long long>(m_multiSim.sampleCount), m_multiSim.mean,
                     m_multiSim.stddev, m_multiSim.upperScore,
                     static_cast<double>(m_multiSim.currentBestScaled) / 1e9, ratioPct,
                     m_multiSim.improvement.toUtf8().constData(), m_multiSim.warning ? 1 : 0);
        // 空闲时 q 变化 → 旧模拟必须清空为「—」（不能把旧 q 的模拟当成当前值）。
        if (m_w->multiSimQ) {
            const double keepQ = m_w->multiSimQ->value();
            m_w->multiSimQ->setValue(keepQ == 7.5 ? 6.5 : 7.5);
            QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
            check(!m_multiSim.has, "模拟上界：空闲时 q 变化清空旧模拟");
            check(m_w->multiSimUpper && m_w->multiSimUpper->text().contains(QStringLiteral("—")),
                  "模拟上界：空闲时 q 变化后模拟上界显示 —");
            check(m_w->multiSimRatio && m_w->multiSimRatio->text().contains(QStringLiteral("—")),
                  "模拟上界：空闲时 q 变化后比值显示 —");
            m_w->multiSimQ->setValue(5.00);
            QCoreApplication::processEvents(QEventLoop::AllEvents, 40);
        }
    }
    // 5.5) 运行中持续更新：真实搜索尚未结束时观察流水行数至少两次增长。
    {
        if (m_w->multiSearchHalf) m_w->multiSearchHalf->setValue(128);   // 128 区块 = 2048 方块
        if (m_w->multiScatterHalf) m_w->multiScatterHalf->setValue(64);  // 64 地狱格 = 512 方块
        if (m_w->multiInfiniteTime) m_w->multiInfiniteTime->setChecked(true);
        updateStartEnabled();
        const int liveStart = m_progressStream ? m_progressStream->lineCount() : 0;
        runMultiFarmSearch();
        // v3.15.2（sim-upper）：搜索中 q 与其它输入一起锁定。
        check(m_multiFarmSearching && m_w->multiSimQ && !m_w->multiSimQ->isEnabled(),
              "模拟上界：搜索中 q 输入锁定");
        int growthSteps = 0;
        int lastCount = liveStart;
        bool grewWhileRunning = false;
        for (int waited = 0; waited < 3000; waited += 25) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            if (m_progressStream) {
                const int lines = m_progressStream->lineCount();
                if (lines > lastCount) {
                    ++growthSteps;
                    lastCount = lines;
                    if (m_multiFarmSearching) grewWhileRunning = true;
                }
            }
            if (!m_multiFarmSearching) break;
            if (growthSteps >= 2) break;
            QThread::msleep(10);
        }
        check(grewWhileRunning, "过程·进度：搜索运行期间流水持续更新（限速后仍多次增长）");
        if (m_multiFarmSearching) cancelSearch();
        bool liveFinished = false;
        for (int waited = 0; waited < 60000; waited += 25) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            if (!m_multiFarmSearching) { liveFinished = true; break; }
            QThread::msleep(10);
        }
        check(liveFinished, "多人：运行中进度验证后取消可正常收尾");
        check(!m_multiFarmSearching && m_w->multiSimQ && m_w->multiSimQ->isEnabled(),
              "模拟上界：搜索结束后 q 输入恢复可编辑");
        check(m_progressStream && m_progressStream->lineCount() > liveStart,
              "过程·进度：运行中新增流水行已写入面板");
    }

    // 6) 取消/超时仍返回结果：再启动后立即取消
    if (m_w->multiCenterX) m_w->multiCenterX->setValue(0);
    if (m_w->multiCenterZ) m_w->multiCenterZ->setValue(0);
    if (m_w->multiSearchHalf) m_w->multiSearchHalf->setValue(32);    // 32 区块 = 512 方块
    if (m_w->multiScatterHalf) m_w->multiScatterHalf->setValue(16);   // 16 地狱格 = 256 方块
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
    // v3.15.2（UI 需求 3）：取消动作也要出现在「过程 · 进度」。
    {
        const QString streamText = m_progressStream ? m_progressStream->allText() : QString();
        check(streamText.contains(QStringLiteral("已请求取消")),
              "过程·进度：取消动作有流水记录");
    }

    // 7) 模式切换必须清空多人农场结果/地图覆盖层
    if (m_w->shapeRingRadio) m_w->shapeRingRadio->setChecked(true);
    updateSearchShapeEnabled();
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    const bool resultCleared = !m_w->resultView || m_w->resultView->toPlainText().isEmpty();
    const bool overlayCleared = !m_map || !m_map->multiFarmOverlay().active;
    check(resultCleared, "切换模式后多人结果文本已清空");
    check(overlayCleared, "切换模式后多人地图覆盖层已清空");

    // ================= v3.15.3：GPU 保存选项重启语义 / 配置迁移 =================
    // 覆盖用户反馈：保存的 GPU 选项重启后显示「未检测」/ 不再检测。用真实 config.json
    // + 与构造阶段相同的恢复/检测入口验证；结束时恢复原配置与 GPU 状态。
    {
        const auto cfgPath = appDirPath() / kConfigFileName;
        std::string savedConfig;
        {
            std::ifstream in(cfgPath);
            if (in) savedConfig.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        const bool keepGpuChecked = m_w->gpuCheck && m_w->gpuCheck->isChecked();
        const bool keepDefaultGpu = m_settings.defaultGpu;
        const bool keepProbeDone = m_gpuProbeDone;
        const bool keepAvailable = m_gpuAvailable;
        const std::string keepProbeReason = m_gpuProbeReason;
        const auto keepGpuScan = m_gpuScan;
        const QStringList keepHistory = m_terminal ? m_terminal->history() : QStringList();

        // (a0) v3.15.5（升级兼容审计）：3.13.18 旧 config.json 的读取 / 默认值 / 清理写回。
        //   旧键表取自 tag v3.13.18 的 writeConfigFile（含 3.15.0 已删除的密度算法块、
        //   已删除的 autoCheckGpuAtStartup / gpuResultSelfOptimize / ringInner / ringOuter）。
        //   这里用真实 loadAppSettings()/writeConfigFile() 验证兼容契约，结束后还原用户配置。
        {
            const auto readCfgText = [&cfgPath]() {
                std::string text;
                std::ifstream in(cfgPath);
                if (in) text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
                return text;
            };
            // 3.13.18 形态配置（故意包含：密度算法块、已删除键、未转义风格的旧字段、未知键、
            // window/gpuBench/terminal 块；cache.maxSizeMB 与 settings.cacheMaxMB 双写）。
            const char* legacy31318 = R"json({
  "version": "v3.13.18",
  "search": { "seed": "12345", "targetCount": 3 },
  "cache": { "maxSizeMB": 10240 },
  "gpu": { "enabled": true },
  "log": { "mode": "brief" },
  "algorithm": { "mode": "layered", "layerBlock": 32, "layerRatio": 1.0, "sampleStep": 8, "sampleExact": false },
  "terminal": { "history": ["help", "setting"] },
  "settings": {
    "wheelAdjust": true, "rememberWindow": true, "autoRestart": false,
    "defaultAlgorithm": "layered", "defaultThreads": 4, "defaultTargetCount": 3,
    "defaultPreset": "near", "defaultGpu": true, "defaultStopAtTarget": true,
    "autoLoadCache": false, "cacheDir": "D:\\SlimeCache", "cacheMaxMB": 10240,
    "logAtStartup": true, "logLevel": 1, "logSubDir": "logs", "logKeepDays": 7,
    "logAutoScroll": true, "logMaxLines": 10000, "showGpuReminder": true,
    "largeRangeWarnChunks": 100000000, "theme": "dark", "language": "en",
    "mapVersion": 0, "fullscreenMode": "borderless", "soundOnComplete": false,
    "soundVolume": 70, "crashDump": true, "debugMode": false, "timingFitEnabled": true,
    "cpuLimitPercent": 80, "gpuLimitPercent": 90, "gpuPatternStream": true,
    "gpuResultSelfOptimize": false, "memLimitMB": 2048, "allowHomogeneousResults": true,
    "autoCheckGpuAtStartup": true, "updateReminderDays": 30, "rateUnit": 1,
    "ringInner": 32, "ringOuter": 160, "ringCoarseStep": 4, "ringStatBands": 4
  },
  "gpuBench": { "cpuRate": 123.0, "gpuRate": 456.0, "device": "TestGPU", "cores": 9999 },
  "window": { "w": 1280, "h": 860, "x": 100, "y": 50 },
  "unknownFutureBlock": { "foo": 1 }
})json";
            {
                std::ofstream out(cfgPath, std::ios::trunc);
                out << legacy31318;
            }
            loadAppSettings();
            check(m_settings.cacheMaxMB == 10240,
                  "旧config：settings.cacheMaxMB 原值保留（不退回新默认 5120）");
            check(m_settings.language == QStringLiteral("en") && m_settings.theme == QStringLiteral("dark"),
                  "旧config：language/theme 原值保留");
            check(m_settings.defaultPreset == QStringLiteral("near") &&
                      m_settings.defaultThreads == 4 && m_settings.defaultTargetCount == 3,
                  "旧config：defaultPreset/defaultThreads/defaultTargetCount 原值保留");
            check(m_settings.cpuLimitPercent == 100 && m_settings.gpuLimitPercent == 100 &&
                      m_settings.memLimitMB == 2048 && m_settings.allowHomogeneousResults,
                  "旧config：占用上限已迁移为100，其余设置保留");
            check(m_settings.autoLoadCache == false && m_settings.updateReminderDays == 30 &&
                      m_settings.rateUnit == 1 && m_settings.ringCoarseStep == 4,
                  "旧config：autoLoadCache/updateReminderDays/rateUnit/ringCoarseStep 原值保留");
            check(m_settings.cacheDir == QStringLiteral("D:\\SlimeCache"),
                  "旧config：cacheDir 反斜杠路径读取正确（转义还原）");
            // 已删除的 ringInner/ringOuter 不再生效；Bedrock 模拟距离用新默认 8。
            check(m_settings.bedrockSimulationDistance == 8,
                  "旧config：已删除 ringInner/ringOuter 忽略，bedrockSimulationDistance 用默认 8");
            // 3.15.5 一次性迁移：无 mapVersionSchema 且 mapVersion=0 ⇒ 最新内置 Java 版本。
            check(m_mapJavaVersionId == slime::defaultJavaVersionId(),
                  "旧config：mapVersion=0 且无 schema ⇒ 一次性迁移到最新内置 Java 版本");
            check(gpuEnabledFromConfig(),
                  "旧config：gpu.enabled=true 仍被识别（升级不会强制关闭用户显式启用）");

            // 写回：旧键清理 + 新键补全 + 合法 JSON。
            writeConfigFile(true, keepHistory);
            const std::string text = readCfgText();
            QJsonParseError perr{};
            const QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromStdString(text), &perr);
            check(perr.error == QJsonParseError::NoError && doc.isObject(),
                  "旧config：清理写回后仍是合法 JSON（QJsonDocument 可解析）");
            const QJsonObject root = doc.object();
            const QJsonObject st = root.value(QStringLiteral("settings")).toObject();
            check(root.value(QStringLiteral("version")).toString() == QLatin1String(kAppVersion),
                  "旧config：写回版本 = 当前构建版本");
            check(st.value(QStringLiteral("mapVersionSchema")).toInt() == 2,
                  "旧config：写回补全 settings.mapVersionSchema=2（迁移一次性生效）");
            check(st.value(QStringLiteral("bedrockSimulationDistance")).toInt() == 8,
                  "旧config：写回补全 settings.bedrockSimulationDistance=8");
            check(st.value(QStringLiteral("language")).toString() == QStringLiteral("en") &&
                      st.value(QStringLiteral("rateUnit")).toInt() == 1 &&
                      root.value(QStringLiteral("cache")).toObject()
                              .value(QStringLiteral("maxSizeMB")).toInt() == 10240,
                  "旧config：写回保留 language/rateUnit/cache.maxSizeMB");
            const bool legacyGone =
                text.find("algorithm") == std::string::npos &&
                text.find("defaultAlgorithm") == std::string::npos &&
                text.find("gpuResultSelfOptimize") == std::string::npos &&
                text.find("autoCheckGpuAtStartup") == std::string::npos &&
                text.find("ringInner") == std::string::npos &&
                text.find("ringOuter") == std::string::npos;
            check(legacyGone, "旧config：密度算法/已删除键写回时被清理");
            check(text.find("unknownFutureBlock") == std::string::npos,
                  "旧config：未知块不被保留（整文件重写的既有契约）");
            check(text.find("multiFarm") == std::string::npos,
                  "旧config：多人农场键仍不写 config.json（从未持久化）");

            // 极老配置（只有 cache.maxSizeMB，没有 settings 块）⇒ 缺键全部回退默认。
            {
                std::ofstream out(cfgPath, std::ios::trunc);
                out << "{ \"cache\": { \"maxSizeMB\": 10240 }, \"gpu\": { \"enabled\": false } }\n";
            }
            loadAppSettings();
            check(m_settings.cacheMaxMB == 10240 &&
                      m_settings.language == QStringLiteral("zh") && m_settings.defaultThreads == 0,
                  "旧config：仅 cache/gpu 的极老配置缺键回退默认（language=zh 等）");

            // 还原用户 config 并把内存设置重新载入（后续用例依赖真实设置）。
            {
                std::ofstream out(cfgPath, std::ios::trunc);
                if (!savedConfig.empty()) out << savedConfig;
            }
            loadAppSettings();
        }

        // (a) gpu.enabled=false + 旧 settings.autoCheckGpuAtStartup=true（向后兼容：旧键被忽略）
        //     ⇒ 未启用，且启动不探测；状态必须显示「未启用」而不是旧的「未检测」。
        {
            std::ofstream out(cfgPath, std::ios::trunc);
            out << "{ \"version\": \"" << kAppVersion << "\", \"gpu\": { \"enabled\": false }, "
                   "\"settings\": { \"autoCheckGpuAtStartup\": true, \"defaultGpu\": false } }\n";
        }
        m_settings.defaultGpu = false;
        {
            QSignalBlocker block(m_w->gpuCheck);
            m_w->gpuCheck->setChecked(false);
        }
        m_gpuProbeDone = false;
        m_gpuAvailable = false;
        m_gpuScan.reset();
        restoreGpuOptionAtStartup();
        maybeAutoCheckGpuAtStartup();
        check(!m_w->gpuCheck->isChecked(), "重启语义：config gpu.enabled=false 恢复为未启用");
        check(m_w->gpuStatus && m_w->gpuStatus->text() == slime::ui::t("ui.207ca70ac3f6"),
              "重启语义：GPU 未启用时状态显示「未启用」而非「未检测」");
        check(!m_gpuProbeDone, "重启语义：GPU 未启用时启动不探测 OpenCL");

        // (b) gpu.enabled=true ⇒ 恢复勾选；未探测时状态不能是「未启用/未检测」。
        writeConfigFile(true, keepHistory);
        {
            QSignalBlocker block(m_w->gpuCheck);
            m_w->gpuCheck->setChecked(false);
        }
        m_gpuProbeDone = false;
        m_gpuAvailable = false;
        restoreGpuOptionAtStartup();
        check(m_w->gpuCheck->isChecked(), "重启语义：config gpu.enabled=true 恢复为已勾选");
        updateGpuStatusUi();
        {
            const QString st = m_w->gpuStatus ? m_w->gpuStatus->text() : QString();
            check(st != slime::ui::t("ui.207ca70ac3f6") && !st.contains(QStringLiteral("未检测")),
                  "重启语义：已启用但尚未探测时状态为明确的待检测提示");
        }

        // (c) settings.defaultGpu=true + gpu.enabled=false ⇒ 不得自动启用；旧字段应被清除。
        m_settings.defaultGpu = true;
        writeConfigFile(false, keepHistory);
        {
            QSignalBlocker block(m_w->gpuCheck);
            m_w->gpuCheck->setChecked(false);
        }
        restoreGpuOptionAtStartup();
        check(!m_w->gpuCheck->isChecked(), "重启语义：旧 settings.defaultGpu=true 不再自动启用 GPU");
        check(!m_settings.defaultGpu, "重启语义：旧 settings.defaultGpu 字段被清除");

        // (d) 已启用时的启动自动检测 —— 仅显式开启 GPU 自检（SLIME_UI315_GPU=1）时触碰 OpenCL。
        if (selftestGpuWanted) {
            m_settings.defaultGpu = false;
            writeConfigFile(true, keepHistory);
            {
                QSignalBlocker block(m_w->gpuCheck);
                m_w->gpuCheck->setChecked(true);
            }
            m_gpuProbeDone = false;
            m_gpuAvailable = false;
            m_gpuScan.reset();
            maybeAutoCheckGpuAtStartup();
            const QString st = m_w->gpuStatus ? m_w->gpuStatus->text() : QString();
            check(m_gpuProbeDone, "重启语义：GPU 已启用时启动自动完成检测");
            check(!st.contains(QStringLiteral("未检测")) &&
                      (m_gpuAvailable ? st.contains(QStringLiteral("可用"))
                                      : st.contains(QStringLiteral("不可用"))),
                  "重启语义：启动检测后状态明确显示可用/不可用");
            std::fprintf(stderr, "[UI315] restart-gpu: available=%d status='%s'\n",
                         m_gpuAvailable ? 1 : 0, st.toUtf8().constData());
        }

        // 还原原始 config 与状态（自检不得改变用户配置 / 显卡会话状态）。
        {
            std::ofstream out(cfgPath, std::ios::trunc);
            if (!savedConfig.empty()) out << savedConfig;
        }
        m_settings.defaultGpu = keepDefaultGpu;
        m_gpuProbeDone = keepProbeDone;
        m_gpuAvailable = keepAvailable;
        m_gpuProbeReason = keepProbeReason;
        m_gpuScan = keepGpuScan;
        {
            QSignalBlocker block(m_w->gpuCheck);
            m_w->gpuCheck->setChecked(keepGpuChecked);
        }
        updateGpuStatusUi();
        syncSettingsPageFromState();
    }

    // ================= v3.15.4：GPU 主开关「关闭即不启用」回归（假 GPU，不依赖真实显卡） =================
    // 覆盖用户反馈的核心 bug 族：先勾选并检测成功（m_gpuScan/m_gpuAvailable 为真），再取消勾选后，
    // 环形预筛 / 多人农场 / 图案搜索仍可能绕过主开关继续使用 GPU。这里用计数假适配器：
    //   * 假适配器 available()=true，但所有能力返回 false（调用方照旧回退 CPU，结果正确）；
    //   * 只统计「有没有人调用 GPU」——关闭时必须 0 次，开启时对应路径必须被调用。
    {
        auto fake = std::make_shared<SelftestCountingGpuScan>();
        const auto cfgPath = appDirPath() / kConfigFileName;
        std::string savedConfig;
        {
            std::ifstream in(cfgPath);
            if (in) savedConfig.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        const bool keepChecked = m_w->gpuCheck && m_w->gpuCheck->isChecked();
        const bool keepDefaultGpu = m_settings.defaultGpu;
        const bool keepProbeDone = m_gpuProbeDone;
        const bool keepAvailable = m_gpuAvailable;
        const std::string keepProbeReason = m_gpuProbeReason;
        const auto keepGpuScan = m_gpuScan;
        const double keepBenchCpu = m_gpuBenchCpuRate;
        const double keepBenchGpu = m_gpuBenchGpuRate;
        const bool keepStream = m_settings.gpuPatternStream;
        const QStringList keepHistory = m_terminal ? m_terminal->history() : QStringList();
        const slime::Pattern keepPattern = m_pattern;
        const bool keepPatternSet = m_patternSet;
        // 基准已有结果 ⇒ 勾选时不会重复启动 GPU 基准线程（避免它的假调用污染计数）。
        m_gpuBenchCpuRate = 1.0;
        m_gpuBenchGpuRate = 1.0;

        // 1) 模拟「曾经勾选并检测成功」，然后真实取消勾选（走 onGpuCheckChanged 的关闭路径）。
        m_gpuScan = fake;
        m_gpuAvailable = true;
        m_gpuProbeDone = true;
        m_gpuProbeReason.clear();
        {
            QSignalBlocker block(m_w->gpuCheck);
            m_w->gpuCheck->setChecked(true);
        }
        m_settings.defaultGpu = true;
        writeConfigFile(true, keepHistory);
        m_w->gpuCheck->setChecked(false);   // 真实信号：应清除 defaultGpu / 停基准 / 生效环境变量
        check(m_w->gpuCheck && !m_w->gpuCheck->isChecked(), "GPU 关闭：复选框为未勾选");
        check(!m_settings.defaultGpu, "GPU 关闭：同步清除「启动时默认启用 GPU」（重启不会又被勾上）");
        check(gpuEnabledFromConfig() == false, "GPU 关闭：config gpu.enabled=false 已落盘");
        {
            std::string cfgText;
            std::ifstream in(cfgPath);
            if (in) cfgText.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            check(cfgText.find("\"enabled\": false") != std::string::npos,
                  "GPU 关闭：config.json 的 gpu.enabled 跟随复选框写为 false");
            check(cfgText.find("\"defaultGpu\": false") != std::string::npos,
                  "GPU 关闭：config.json 的 settings.defaultGpu 写为 false");
        }
        check(m_settingsPage && !m_settingsPage->currentValues().defaultGpu,
              "GPU 关闭：设置页「默认启用 GPU」同步为未勾选（不会被 60ms 自动生效写回旧值）");
        check(m_w->gpuStreamCheck && !m_w->gpuStreamCheck->isEnabled(),
              "GPU 关闭：次级开关「图案 GPU 流式」立即禁用");
        check(qgetenv("SLIME_GPU_PATTERN") == QByteArray("0"),
              "GPU 关闭：引擎环境变量 SLIME_GPU_PATTERN 立即归零");
        check(gpuScanForNewRun() == nullptr, "GPU 关闭：gpuScanForNewRun() 不返回任何 GPU 会话");

        // 2) 环形搜索：先前检测成功 + 已取消勾选 ⇒ 不得注入、不得调用 GPU。
        if (m_w->farmRadio) m_w->farmRadio->setChecked(true);
        if (m_w->shapeRingRadio) m_w->shapeRingRadio->setChecked(true);
        updateSearchShapeEnabled();
        if (m_w->seedEdit) m_w->seedEdit->setText(QStringLiteral("12345"));
        if (m_w->ringScanCombo) {
            const int idx = m_w->ringScanCombo->findData(3);   // 预筛档（会走 prescanSeeds）
            if (idx >= 0) m_w->ringScanCombo->setCurrentIndex(idx);
        }
        for (QSpinBox* sb : { m_w->minX, m_w->maxX, m_w->minZ, m_w->maxZ }) {
            if (sb) sb->setValue(sb == m_w->maxX || sb == m_w->maxZ ? 20 : -20);
        }
        if (m_w->targetCount) m_w->targetCount->setValue(1);
        if (m_w->minCoverage) m_w->minCoverage->setValue(0.0);
        if (m_w->simDistance) m_w->simDistance->setValue(8);
        const int callsBeforeRingOff = fake->calls.load();
        m_lastRingGpuInjected = true;   // 先置脏，确认 runRingSearch 会重新判定
        runRingSearch();
        const bool ringOffDone = waitForRingSearchIdle(30000);
        check(ringOffDone, "GPU关闭：环形搜索完成（CPU）");
        check(!m_lastRingGpuInjected, "GPU关闭：环形搜索未注入 GpuScan（检测过也不注入）");
        check(fake->calls.load() == callsBeforeRingOff,
              "GPU关闭：环形预筛/覆盖未调用 GPU（假适配器调用次数为 0）");
        std::fprintf(stderr, "[UI315] gpu-off ring: injected=%d calls=%d\n",
                     m_lastRingGpuInjected ? 1 : 0, fake->calls.load() - callsBeforeRingOff);

        // 3) 多人农场（全量精确档）：不得请求/调用 GPU，结果文本明确写 CPU。
        if (m_w->shapeSquareRadio) m_w->shapeSquareRadio->setChecked(true);
        updateSearchShapeEnabled();
        if (m_w->seedEdit) m_w->seedEdit->setText(QStringLiteral("0"));
        if (m_w->multiCenterX) m_w->multiCenterX->setValue(1);
        if (m_w->multiCenterZ) m_w->multiCenterZ->setValue(-1);
        if (m_w->multiSearchHalf) m_w->multiSearchHalf->setValue(16);
        if (m_w->multiScatterHalf) m_w->multiScatterHalf->setValue(8);
        if (m_w->multiPortalCount) m_w->multiPortalCount->setValue(2);
        if (m_w->multiInfiniteTime) m_w->multiInfiniteTime->setChecked(false);
        if (m_w->multiTimeHours) m_w->multiTimeHours->setValue(0.5);
        if (m_w->multiMode) m_w->multiMode->setCurrentIndex(0);   // 全量精确
        m_multiPlans.clear();
        const int callsBeforeMultiOff = fake->calls.load();
        runMultiFarmSearch();
        bool multiOffDone = false;
        for (int waited = 0; waited < 90000; waited += 25) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            if (!m_multiFarmSearching) { multiOffDone = true; break; }
            QThread::msleep(10);
        }
        check(multiOffDone, "GPU关闭：多人农场搜索完成（CPU）");
        check(!m_lastMultiGpuRequested && !m_lastMultiGpuUsed && !m_lastMultiGpuScoreUsed,
              "GPU关闭：多人农场未请求/未使用 GPU");
        check(fake->calls.load() == callsBeforeMultiOff, "GPU关闭：多人农场未调用 GPU（假适配器 0 次）");
        {
            const QString report = m_w->resultView ? m_w->resultView->toPlainText() : QString();
            check(report.contains(QStringLiteral("未启用，本次使用 CPU")),
                  "GPU关闭：多人农场结果文本明确标注「未启用，本次使用 CPU」");
            std::fprintf(stderr, "[UI315] gpu-off multi: requested=%d used=%d calls=%d\n",
                         m_lastMultiGpuRequested ? 1 : 0, m_lastMultiGpuUsed ? 1 : 0,
                         fake->calls.load() - callsBeforeMultiOff);
        }

        // 4) 图案（窗口）搜索：不得注入 GPU，过程摘要如实写 CPU。
        if (m_w->strictRadio) m_w->strictRadio->setChecked(true);
        updateSearchShapeEnabled();
        if (m_w->seedEdit) m_w->seedEdit->setText(QStringLiteral("12345"));
        for (QSpinBox* sb : { m_w->minX, m_w->maxX, m_w->minZ, m_w->maxZ }) {
            if (sb) sb->setValue(sb == m_w->maxX || sb == m_w->maxZ ? 20 : -20);
        }
        {
            slime::Pattern p(1, 1);
            p.set(0, 0, CellState::Green);
            m_pattern = p;
            m_patternSet = true;
        }
        const int callsBeforeWindowOff = fake->calls.load();
        m_lastSearchGpuInjected = true;   // 先置脏，确认 startSearch 会重新判定
        startSearch();
        bool windowOffDone = false;
        for (int waited = 0; waited < 60000; waited += 25) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            if (!m_running) { windowOffDone = true; break; }
            QThread::msleep(10);
        }
        check(windowOffDone, "GPU关闭：图案搜索完成（CPU）");
        check(!m_lastSearchGpuInjected, "GPU关闭：图案搜索未注入 GpuScan");
        check(!m_lastOutcome.gpuScanUsed && !m_lastOutcome.gpuMatchUsed,
              "GPU关闭：图案搜索结果 gpuScan/gpuMatch 均为 0");
        check(processSummaryText(m_lastOutcome).contains(QStringLiteral("CPU")),
              "GPU关闭：图案搜索过程摘要如实写 CPU 路径");
        check(fake->calls.load() == callsBeforeWindowOff, "GPU关闭：图案搜索未调用 GPU（假适配器 0 次）");
        std::fprintf(stderr, "[UI315] gpu-off window: injected=%d calls=%d\n",
                     m_lastSearchGpuInjected ? 1 : 0, fake->calls.load() - callsBeforeWindowOff);

        // 5) 重新勾选（假适配器可用）⇒ 对应路径必须真的把工作交给 GPU；次级开关立即生效。
        m_w->gpuCheck->setChecked(true);
        check(gpuScanForNewRun() != nullptr, "GPU开启：gpuScanForNewRun() 返回可用会话");
        check(m_w->gpuStreamCheck && m_w->gpuStreamCheck->isEnabled(),
              "GPU开启：次级开关「图案 GPU 流式」恢复可用");
        {
            // 次级开关即时生效（此前只在整图估算路径写环境变量，普通搜索永不生效）。
            m_w->gpuStreamCheck->setChecked(false);
            check(qgetenv("SLIME_GPU_PATTERN") == QByteArray("0"),
                  "次级开关：图案流式取消勾选 ⇒ SLIME_GPU_PATTERN=0（立即）");
            m_w->gpuStreamCheck->setChecked(true);
            check(qgetenv("SLIME_GPU_PATTERN") == QByteArray("1"),
                  "次级开关：图案流式勾选 ⇒ SLIME_GPU_PATTERN=1（立即）");
            check(m_settingsPage && m_settingsPage->currentValues().gpuPatternStream,
                  "次级开关：搜索页高级面板与设置页同一份值（不会互相覆盖）");
        }
        if (m_w->ringScanCombo) {
            const int idx = m_w->ringScanCombo->findData(3);
            if (idx >= 0) m_w->ringScanCombo->setCurrentIndex(idx);
        }
        // 切回单人农场（环形）模式：上一步图案搜索把一级分类切到了「图案搜索」。
        if (m_w->farmRadio) m_w->farmRadio->setChecked(true);
        if (m_w->shapeRingRadio) m_w->shapeRingRadio->setChecked(true);
        updateSearchShapeEnabled();
        const int callsBeforeRingOn = fake->calls.load();
        runRingSearch();
        const bool ringOnDone = waitForRingSearchIdle(30000);
        check(ringOnDone, "GPU开启：环形搜索完成");
        check(m_lastRingGpuInjected, "GPU开启：环形搜索注入 GpuScan（可用且已勾选）");
        check(fake->calls.load() > callsBeforeRingOn, "GPU开启：环形预筛/覆盖确实调用 GPU");
        std::fprintf(stderr, "[UI315] gpu-on ring: injected=%d calls=%d\n",
                     m_lastRingGpuInjected ? 1 : 0, fake->calls.load() - callsBeforeRingOn);
        if (m_w->shapeSquareRadio) m_w->shapeSquareRadio->setChecked(true);
        updateSearchShapeEnabled();
        m_multiPlans.clear();
        const int callsBeforeMultiOn = fake->calls.load();
        runMultiFarmSearch();
        bool multiOnDone = false;
        for (int waited = 0; waited < 90000; waited += 25) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            if (!m_multiFarmSearching) { multiOnDone = true; break; }
            QThread::msleep(10);
        }
        check(multiOnDone, "GPU开启：多人农场搜索完成");
        check(m_lastMultiGpuRequested, "GPU开启：多人农场精确档请求 GpuScan");
        check(fake->calls.load() > callsBeforeMultiOn, "GPU开启：多人农场确实调用 GPU（位图/评分接口）");
        std::fprintf(stderr, "[UI315] gpu-on multi: requested=%d used=%d calls=%d\n",
                     m_lastMultiGpuRequested ? 1 : 0, m_lastMultiGpuUsed ? 1 : 0,
                     fake->calls.load() - callsBeforeMultiOn);
        // v3.15.5（fast-gpu）：快速全图档也必须注入 GPU，并由核心按数据规模决定是否实际使用；
        // 假适配器所有能力返回 false ⇒ 必须如实回退 CPU 并给出原因（不能伪造 gpuUsed）。
        if (m_w->multiMode) m_w->multiMode->setCurrentIndex(1);   // 快速全图档
        m_multiPlans.clear();
        const int callsBeforeFastOn = fake->calls.load();
        runMultiFarmSearch();
        bool fastOnDone = false;
        for (int waited = 0; waited < 90000; waited += 25) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            if (!m_multiFarmSearching) { fastOnDone = true; break; }
            QThread::msleep(10);
        }
        check(fastOnDone, "GPU开启：快速全图档搜索完成");
        check(m_lastMultiGpuRequested && m_lastMultiGpuTierFast,
              "GPU开启：快速全图档注入 GpuScan（gpuRequested=1, tier=fast）");
        check(fake->calls.load() > callsBeforeFastOn, "GPU开启：快速全图档确实尝试调用 GPU");
        check(!m_lastMultiGpuUsed && !m_lastMultiGpuScoreUsed,
              "GPU开启：假适配器失败时快速全图档不伪造 gpuUsed/gpuScoreUsed");
        check(!m_lastMultiGpuSkipReason.isEmpty(), "GPU开启：快速全图档 GPU 回退原因非空（不静默）");
        {
            const QString fastReport = m_w->resultView ? m_w->resultView->toPlainText() : QString();
            check(fastReport.contains(QStringLiteral("GPU：")),
                  "GPU开启：快速全图档结果文本含 GPU 行");
        }
        std::fprintf(stderr,
                     "[UI315] gpu-on fast: requested=%d used=%d score=%d calls=%d reason='%s'\n",
                     m_lastMultiGpuRequested ? 1 : 0, m_lastMultiGpuUsed ? 1 : 0,
                     m_lastMultiGpuScoreUsed ? 1 : 0, fake->calls.load() - callsBeforeFastOn,
                     m_lastMultiGpuSkipReason.toUtf8().constData());
        if (m_w->multiMode) m_w->multiMode->setCurrentIndex(0);   // 还原精确档
        if (m_w->strictRadio) m_w->strictRadio->setChecked(true);
        updateSearchShapeEnabled();
        const int callsBeforeWindowOn = fake->calls.load();
        startSearch();
        bool windowOnDone = false;
        for (int waited = 0; waited < 60000; waited += 25) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            if (!m_running) { windowOnDone = true; break; }
            QThread::msleep(10);
        }
        check(windowOnDone, "GPU开启：图案搜索完成");
        check(m_lastSearchGpuInjected, "GPU开启：图案搜索注入 GpuScan（可用且已勾选）");
        std::fprintf(stderr, "[UI315] gpu-on window: injected=%d calls=%d\n",
                     m_lastSearchGpuInjected ? 1 : 0, fake->calls.load() - callsBeforeWindowOn);

        // 6) 还原用户配置 / 设置 / GPU 会话状态（自检不得改变真实状态）。
        {
            std::ofstream out(cfgPath, std::ios::trunc);
            if (!savedConfig.empty()) out << savedConfig;
        }
        m_settings.defaultGpu = keepDefaultGpu;
        m_settings.gpuPatternStream = keepStream;
        m_gpuProbeDone = keepProbeDone;
        m_gpuAvailable = keepAvailable;
        m_gpuProbeReason = keepProbeReason;
        m_gpuScan = keepGpuScan;
        m_gpuBenchCpuRate = keepBenchCpu;
        m_gpuBenchGpuRate = keepBenchGpu;
        m_pattern = keepPattern;
        m_patternSet = keepPatternSet;
        {
            QSignalBlocker block(m_w->gpuCheck);
            m_w->gpuCheck->setChecked(keepChecked);
            if (m_w->gpuStreamCheck) m_w->gpuStreamCheck->setChecked(keepStream);
        }
        if (m_w->farmRadio) m_w->farmRadio->setChecked(true);
        if (m_w->shapeRingRadio) m_w->shapeRingRadio->setChecked(true);
        updateSearchShapeEnabled();
        applyGpuRuntimeTuningEnv();
        updateGpuSecondaryEnabled();
        updateGpuStatusUi();
        syncSettingsPageFromState();
    }

    // ================= v3.15.4：设置开关「启动时自动加载缓存」真实生效 =================
    // 该开关此前只存在于设置页/配置里，从未被读取（构造阶段永远加载缓存索引）。
    {
        const auto root = std::filesystem::temp_directory_path() /
                          ("slime_selftest_autoload_" +
                           std::to_string(QCoreApplication::applicationPid()));
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
        std::filesystem::create_directories(root / "local", ec);
        // 缓存 pack 要求 1024 区块对齐（1 个 block = 1024×1024）。
        std::vector<uint8_t> bitmap((1024 * 1024 + 7) / 8, 0xFF);
        slime::cache::PackRect rect;
        rect.minX = 0;
        rect.maxX = 1023;
        rect.minZ = 0;
        rect.maxZ = 1023;
        std::string packErr;
        const bool packOk = slime::cache::writePack(root / "local" / "pack-000001.slmz", rect,
                                                    bitmap.data(), bitmap.size(), &packErr);
        check(packOk, "设置开关：测试缓存 pack 写入成功");
        std::fprintf(stderr, "[UI315] autoload-cache pack: ok=%d err='%s'\n", packOk ? 1 : 0,
                     packErr.c_str());
        if (packOk) {
            // 建好 index.json（正常导入流程也会写索引；loadCacheStoreAtStartup 只读索引）。
            {
                slime::cache::CacheStore idxStore(root);
                std::string idxErr;
                const bool idxOk = idxStore.load(&idxErr, true);
                check(idxOk && !idxStore.packs().empty(), "设置开关：测试缓存索引建立成功");
                std::fprintf(stderr, "[UI315] autoload-cache index: ok=%d packs=%zu err='%s'\n",
                             idxOk ? 1 : 0, idxStore.packs().size(), idxErr.c_str());
            }
            const auto cfgPath = appDirPath() / kConfigFileName;
            std::string savedConfig;
            {
                std::ifstream in(cfgPath);
                if (in) savedConfig.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            }
            const bool keepAuto = m_settings.autoLoadCache;
            const QStringList keepHistory = m_terminal ? m_terminal->history() : QStringList();
            auto keepStore = std::move(m_cacheStore);
            // (a) 关闭 ⇒ 启动不加载缓存索引（即使磁盘上已有 pack）。
            m_settings.autoLoadCache = false;
            writeConfigFile(m_w->gpuCheck && m_w->gpuCheck->isChecked(), keepHistory);
            m_cacheStore = std::make_unique<slime::cache::CacheStore>(root);
            loadCacheStoreAtStartup();
            check(m_cacheStore->packs().empty(),
                  "设置开关：autoLoadCache=false 时启动不加载缓存索引（磁盘有 pack）");
            std::fprintf(stderr, "[UI315] autoload-cache off: packs=%zu\n", m_cacheStore->packs().size());
            // (b) 打开 ⇒ 启动加载缓存索引。
            m_settings.autoLoadCache = true;
            writeConfigFile(m_w->gpuCheck && m_w->gpuCheck->isChecked(), keepHistory);
            m_cacheStore = std::make_unique<slime::cache::CacheStore>(root);
            loadCacheStoreAtStartup();
            check(!m_cacheStore->packs().empty(),
                  "设置开关：autoLoadCache=true 时启动加载缓存索引");
            std::fprintf(stderr, "[UI315] autoload-cache on: packs=%zu\n", m_cacheStore->packs().size());
            // 还原：缓存存储、设置、配置文件。
            m_cacheStore = std::move(keepStore);
            m_settings.autoLoadCache = keepAuto;
            {
                std::ofstream out(cfgPath, std::ios::trunc);
                if (!savedConfig.empty()) out << savedConfig;
            }
        }
        std::filesystem::remove_all(root, ec);
    }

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
        if (m_w->ringScanCombo) {
            check(m_w->ringScanCombo->minimumSizeHint().width() < 300, "布局：环形扫描下拉宽度正常");
            const int iFast = m_w->ringScanCombo->findData(0);
            const int iK3 = m_w->ringScanCombo->findData(3);
            const int iPhase = m_w->ringScanCombo->findData(4);
            const int iExact = m_w->ringScanCombo->findData(1);
            check(iFast >= 0 && iK3 > iFast && iPhase < 0 && iExact > iK3,
                  "算法档位顺序：撒点 < 环带上界复核 < 穷举精确（相位加速已移除）");
        }
        if (m_w->advancedToggle && m_w->advancedGroup) {
            m_w->advancedToggle->setChecked(false);
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
            check(m_w->advancedPanel && m_w->advancedPanel->isHidden(), "高级设置：默认收起");
            check(m_w->allowHomogeneous && !m_w->allowHomogeneous->isHidden(), "结果限制：相似密度开关在搜索区可见");
            check(m_w->startPointRow && !m_w->startPointRow->isHidden(), "起始点：常态显示");
            m_w->advancedToggle->setChecked(true);
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
            check(m_w->advancedPanel && !m_w->advancedPanel->isHidden() && !m_w->advancedGroup->isHidden(),
                  "高级设置：展开后性能区可见");
            m_w->advancedToggle->setChecked(false);
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        }

        // 2) 多人农场数值输入：新单位（主世界区块 / 地狱格 / 小时）+ 换行不裁剪
        if (m_w->shapeSquareRadio) m_w->shapeSquareRadio->setChecked(true);
        updateSearchShapeEnabled();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 150);
        if (m_w->multiFarmPanel) {
            int unitOverworld = 0;
            int unitNether = 0;
            int unitHours = 0;
            int unitCount = 0;
            const auto labels = m_w->multiFarmPanel->findChildren<QLabel*>();
            for (QLabel* l : labels) {
                if (!l) continue;
                if (l->text() == slime::ui::t("ui.multiFarm.unit.overworldChunks")) ++unitOverworld;
                else if (l->text() == slime::ui::t("ui.multiFarm.unit.netherBlocks")) ++unitNether;
                else if (l->text() == slime::ui::t("ui.multiFarm.unit.hours")) ++unitHours;
                else if (l->text() == slime::ui::t("ui.multiFarm.unit.count")) ++unitCount;
            }
            check(unitOverworld >= 2, "多人农场：搜索中心/搜索范围带「主世界 / 区块」单位");
            check(unitNether >= 1, "多人农场：收集范围带「地狱 / 格」单位");
            check(unitHours >= 1, "多人农场：时间预算带「小时」单位");
            check(unitCount >= 1, "多人农场：收集所用地狱门数带「个」单位");
            // 换行：多人面板提示必须自动换行且不被裁剪；左栏在 1280 / 1000 宽都不应出现横向滚动条。
            check(m_w->multiHint && m_w->multiHint->wordWrap(), "多人农场：提示文本自动换行");
            if (m_w->multiHint) {
                const QFontMetrics fm(m_w->multiHint->font());
                const int need = fm.boundingRect(
                                        QRect(0, 0, (std::max)(1, m_w->multiHint->width()), 100000),
                                        Qt::TextWordWrap, m_w->multiHint->text())
                                     .height();
                check(m_w->multiHint->height() + 1 >= need, "多人农场：提示换行后高度足够（不裁剪）");
            }
            bool unitLabelsFit = true;
            for (QLabel* l : labels) {
                if (!l || !l->isVisible() || l->text().isEmpty()) continue;
                if (l->wordWrap()) continue;   // 自动换行标签的宽度可以小于整行文本宽度
                const QFontMetrics fm(l->font());
                if (fm.horizontalAdvance(l->text()) > l->width() + 2) unitLabelsFit = false;
            }
            check(unitLabelsFit, "多人农场：名称/单位标签不被裁剪");
            checkLeftPanelFits("布局：多人农场左栏无横向滚动条（1280 宽）");
            maybeShot(QStringLiteral("ui315_03_multi_farm_units"), m_w->multiFarmPanel);
            resize(1000, 650);
            QCoreApplication::processEvents(QEventLoop::AllEvents, 200);
            checkLeftPanelFits("布局：多人农场左栏无横向滚动条（1000 宽）");
            maybeShot(QStringLiteral("ui315_03b_multi_farm_narrow"),
                      (m_w->mainScroll ? static_cast<QWidget*>(m_w->mainScroll)
                                       : static_cast<QWidget*>(this)));
            resize(1280, 860);
            QCoreApplication::processEvents(QEventLoop::AllEvents, 150);
            if (m_w->multiPortalCount) {
                const int keep = m_w->multiPortalCount->value();
                m_w->multiPortalCount->setValue(3);
                check(m_w->multiPortalCount->value() == 3, "多人农场：K 值读写解析不变");
                m_w->multiPortalCount->setValue(keep);
            }
            // v3.15.2：小数小时预算输入（QDoubleSpinBox）读写正确。
            if (m_w->multiTimeHours) {
                m_w->multiTimeHours->setValue(0.5);
                check(m_w->multiTimeHours->value() == 0.5, "多人农场：时间预算支持 0.5 小时");
                m_w->multiTimeHours->setValue(1.5);
                check(m_w->multiTimeHours->value() == 1.5, "多人农场：时间预算支持 1.5 小时");
                m_w->multiTimeHours->setValue(8.0);
                check(m_w->multiTimeHours->value() == 8.0, "多人农场：时间预算支持 8.0 小时");
                m_w->multiTimeHours->setValue(0.5);
            }
            // v3.15.4（用户反馈：多农场时间预算第二位小数无法调整；同类小数控件一并检查）：
            //   步长必须是「1 个最小显示单位」，且键盘输入/箭头步进都要能落到第二位小数。
            if (auto* hours = m_w->multiTimeHours) {
                check(hours->decimals() == 2, "多人农场：时间预算保留 2 位小数");
                check(std::fabs(hours->singleStep() - 0.01) < 1e-12,
                      "多人农场：时间预算步长 0.01（箭头可调第二位小数）");
                check(hours->locale().decimalPoint() == QLatin1Char('.'),
                      "多人农场：时间预算小数点固定为 '.'（不受系统 locale 影响）");
                check(std::fabs(typedSpinValue(hours, "1.01") - 1.01) < 1e-9,
                      "多人农场：时间预算可键入 1.01 小时");
                check(std::fabs(typedSpinValue(hours, "1.25") - 1.25) < 1e-9,
                      "多人农场：时间预算可键入 1.25 小时");
                check(std::fabs(typedSpinValue(hours, "2.34") - 2.34) < 1e-9,
                      "多人农场：时间预算可键入 2.34 小时");
                check(std::fabs(typedSpinValue(hours, "0.05") - 0.05) < 1e-9,
                      "多人农场：时间预算可键入 0.05 小时（下限放宽到 0.01）");
                typedSpinValue(hours, "1.01");
                hours->stepUp();
                const double evUp = hours->value();
                check(std::fabs(evUp - 1.02) < 1e-9,
                      "多人农场：时间预算 ↑ 从 1.01 到 1.02（第二位小数生效）");
                hours->stepDown();
                hours->stepDown();
                const double evDown = hours->value();
                check(std::fabs(evDown - 1.00) < 1e-9,
                      "多人农场：时间预算 ↓ 从 1.02 到 1.00");
                // 键入 1.25 后直接按箭头：以键入值为基准逐 0.01 调整（1.25 → 1.26）。
                typedSpinValue(hours, "1.25");
                hours->stepUp();
                check(std::fabs(hours->value() - 1.26) < 1e-9,
                      "多人农场：键入 1.25 后直接按 ↑ 得到 1.26（第二位小数可微调）");
                std::fprintf(stderr,
                             "[UI315] decimal-spin: step=%.2f typed=[1.01/1.25/2.34/0.05] "
                             "up=%.2f down2=%.2f typed125up=%.2f\n",
                             hours->singleStep(), evUp, evDown, hours->value());
                // 对照旧实现（decimals=2 + step=0.5 + keyboardTracking=false）：
                //   箭头/stepUp 每次固定加 0.5 —— 从 1.00 只能到 1.50，键入 1.25 后按 ↑ 到 1.75，
                //   因此第二位小数无法用箭头调到（用户反馈的场景）。
                {
                    QDoubleSpinBox legacy;
                    legacy.setRange(0.1, 1000000.0);
                    legacy.setDecimals(2);
                    legacy.setSingleStep(0.5);
                    legacy.setKeyboardTracking(false);
                    legacy.setValue(1.0);
                    legacy.stepUp();
                    const double legacyUp = legacy.value();
                    typedSpinValue(&legacy, "1.25");
                    legacy.stepUp();
                    const double legacyTypedUp = legacy.value();
                    std::fprintf(stderr,
                                 "[UI315] decimal-spin-legacy: up_from_1.00=%.2f typed_1.25_up=%.2f\n",
                                 legacyUp, legacyTypedUp);
                }
                hours->setValue(0.5);
            }
            if (auto* q = m_w->multiSimQ) {
                check(std::fabs(q->singleStep() - 0.01) < 1e-12, "模拟上界：q 步长 0.01%");
                check(std::fabs(typedSpinValue(q, "5.13") - 5.13) < 1e-9,
                      "模拟上界：q 可键入 5.13%");
                q->stepUp();
                check(std::fabs(q->value() - 5.14) < 1e-9, "模拟上界：q ↑ 从 5.13 到 5.14");
                q->setValue(5.00);
            }
            if (auto* cov = m_w->minCoverage) {
                check(std::fabs(cov->singleStep() - 0.001) < 1e-12, "最小密度：步长 0.001");
                check(std::fabs(typedSpinValue(cov, "0.301") - 0.301) < 1e-9,
                      "最小密度：可键入 0.301");
                cov->stepUp();
                check(std::fabs(cov->value() - 0.302) < 1e-9, "最小密度：↑ 从 0.301 到 0.302");
                cov->setValue(0.3);
            }
            updateMultiFarmEstimate();
            check(m_w->multiEstimate && m_w->multiEstimate->text().contains(QStringLiteral("小时")),
                  "多人农场：耗时估计同时给出小时量级");
            // v3.15.3（用户反馈：时间预算/无限时间改了但预计耗时标签不刷新）：
            // 快速全图档的预计耗时依赖时间预算；改预算/切无限必须在控件信号里同步刷新标签。
            {
                const int keepMode = m_w->multiMode ? m_w->multiMode->currentIndex() : 0;
                const int keepSearch = m_w->multiSearchHalf->value();
                const int keepScatter = m_w->multiScatterHalf->value();
                const int keepK = m_w->multiPortalCount->value();
                const double keepHours = m_w->multiTimeHours->value();
                const bool keepInfinite = m_w->multiInfiniteTime->isChecked();
                m_w->multiMode->setCurrentIndex(1);        // 快速全图（预算参与估计）
                m_w->multiSearchHalf->setValue(2048);      // 2048 区块
                m_w->multiScatterHalf->setValue(64);       // 64 地狱格
                m_w->multiPortalCount->setValue(2);
                m_w->multiInfiniteTime->setChecked(false);
                m_w->multiTimeHours->setEnabled(true);
                m_w->multiTimeHours->setValue(0.5);        // 触发 valueChanged
                const QString halfHourText = m_w->multiEstimate->text();
                const auto estimateFor = [&](int64_t budgetMs) {
                    return slime::estimateMultiFarmTime(
                        m_w->multiSearchHalf->value() * 16, m_w->multiScatterHalf->value() * 8,
                        m_w->multiPortalCount->value(), slime::MultiFarmSearchMode::FastFullMap,
                        m_w->threads ? m_w->threads->value() : 0, budgetMs);
                };
                const slime::MultiFarmEstimate est8h =
                    estimateFor(static_cast<int64_t>(std::llround(8.0 * 3600000.0)));
                m_w->multiTimeHours->setValue(8.0);
                const QString eightHourText = m_w->multiEstimate->text();
                check(halfHourText != eightHourText,
                      "多人：修改时间预算同步刷新预计耗时标签");
                check(eightHourText.contains(
                          QStringLiteral("约 %1 秒").arg(est8h.seconds, 0, 'f', 1)),
                      "多人：修改时间预算后预计耗时按新预算重算");
                const slime::MultiFarmEstimate estInfinite = estimateFor(0);
                m_w->multiInfiniteTime->setChecked(true);
                const QString infiniteText = m_w->multiEstimate->text();
                check(infiniteText != eightHourText,
                      "多人：切换「无限时间」同步刷新预计耗时标签");
                check(infiniteText.contains(
                          QStringLiteral("约 %1 秒").arg(estInfinite.seconds, 0, 'f', 1)),
                      "多人：无限时间预计耗时按不限时完整工作量重算");
                // 恢复原控件状态。
                m_w->multiInfiniteTime->setChecked(keepInfinite);
                m_w->multiTimeHours->setEnabled(!keepInfinite);
                m_w->multiTimeHours->setValue(keepHours);
                m_w->multiSearchHalf->setValue(keepSearch);
                m_w->multiScatterHalf->setValue(keepScatter);
                m_w->multiPortalCount->setValue(keepK);
                if (m_w->multiMode) m_w->multiMode->setCurrentIndex(keepMode);
                updateMultiFarmEstimate();
            }
            // v3.15.3（预算提示同步）：RAM 预算摘要 / 缓存构建预算控件随设置变化刷新。
            // 注意：自动内存模式的摘要数字随系统可用物理内存浮动，不做「恢复后文本相等」
            // 断言；用固定手动值验证同步方向，再恢复原设置。
            if (m_w->memoryBudgetLabel && m_w->bBudget) {
                const int keepMem = m_settings.memLimitMB;
                const int keepCache = m_settings.cacheMaxMB;
                AppSettings budgetSettings = m_settings;
                budgetSettings.memLimitMB = 1024;   // 手动值 → 摘要文本确定
                budgetSettings.cacheMaxMB = std::clamp(keepCache + 1024, 64, 32768);
                applyAppSettings(budgetSettings);
                const bool ramSynced = m_w->memoryBudgetLabel->text().contains(QStringLiteral("1024"));
                if (!ramSynced) {
                    std::fprintf(stderr, "[UI315] ram-sync mismatch after=1024 text='%s'\n",
                                 m_w->memoryBudgetLabel->text().toUtf8().constData());
                }
                check(ramSynced, "RAM 预算摘要跟随内存上限设置同步刷新");
                check(m_w->bBudget->value() == budgetSettings.cacheMaxMB,
                      "缓存构建页预算控件跟随缓存容量设置同步");
                const QString summary1024 = m_w->memoryBudgetLabel->text();
                budgetSettings.memLimitMB = 2048;
                applyAppSettings(budgetSettings);
                check(m_w->memoryBudgetLabel->text() != summary1024 &&
                          m_w->memoryBudgetLabel->text().contains(QStringLiteral("2048")),
                      "RAM 预算摘要随内存上限继续同步刷新");
                // 恢复原设置（自动模式数值随系统可用内存浮动，只校验设置已回落）。
                budgetSettings.memLimitMB = keepMem;
                budgetSettings.cacheMaxMB = keepCache;
                applyAppSettings(budgetSettings);
                check(m_settings.memLimitMB == keepMem && m_settings.cacheMaxMB == keepCache,
                      "恢复内存/缓存上限设置");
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
            // v3.15.6.0：结果列顺序 排名/折算面积/覆盖率/建议挂机坐标/距离/传送
            {
                const QStringList expected = {
                    slime::ui::t("ui.db669ff2ab99"),
                    slime::ui::t("ui.result_area_header"),
                    slime::ui::t("ui.f90554a29e42"),
                    slime::ui::t("ui.result_afk_coord_header"),
                    slime::ui::t("ui.b3480678b68e"),
                    slime::ui::t("ui.tp_command_header")};
                bool orderOk = tb->columnCount() == expected.size();
                for (int c = 0; orderOk && c < expected.size(); ++c) {
                    const auto* hdr = tb->horizontalHeaderItem(c);
                    orderOk = hdr && hdr->text() == expected.at(c);
                }
                check(orderOk, "result columns order rank/area/coverage/coord/distance/tp");
                std::printf("[UI315] result-columns: order_ok=%d count=%d\n", orderOk ? 1 : 0,
                            tb->columnCount());
            }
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
                        (c == 1 || c == 2 || c == 4)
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

    // v3.15.2：最终截图同时覆盖「多人农场新单位输入」与「过程 · 进度」的多农场流水。
    //   - 切到多人农场，用区块 / 地狱格 / 小时参数跑一次小范围搜索；
    //   - 展开底部过程面板并停在「进度」分类，让截图能人工复核单位、换行与流水文本。
    {
        if (m_w->farmRadio) m_w->farmRadio->setChecked(true);
        if (m_w->shapeSquareRadio) m_w->shapeSquareRadio->setChecked(true);
        updateSearchShapeEnabled();
        if (m_w->seedEdit) m_w->seedEdit->setText(QStringLiteral("0"));
        if (m_w->multiCenterX) m_w->multiCenterX->setValue(0);
        if (m_w->multiCenterZ) m_w->multiCenterZ->setValue(0);
        if (m_w->multiSearchHalf) m_w->multiSearchHalf->setValue(16);   // 16 区块
        if (m_w->multiScatterHalf) m_w->multiScatterHalf->setValue(8);  // 8 地狱格
        if (m_w->multiPortalCount) m_w->multiPortalCount->setValue(2);
        if (m_w->multiInfiniteTime) m_w->multiInfiniteTime->setChecked(false);
        if (m_w->multiTimeHours) m_w->multiTimeHours->setValue(1.5);    // 1.5 小时
        resize(1280, 860);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 100);
        runMultiFarmSearch();
        for (int waited = 0; waited < 60000; waited += 25) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            if (!m_multiFarmSearching) break;
            QThread::msleep(10);
        }
        check(!m_multiFarmSearching, "多人：最终截图前搜索已结束");
        // 停靠面板：折叠时先展开（showDock 对「已展开的同一页签」是收起语义，不能无条件调用）。
        if (m_dockCollapsed) showDock(0);
        selectBottomCategory(0);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 300);
        check(m_progressStream && m_progressStream->isVisible() &&
                  m_progressStream->lineCount() > 0,
              "过程·进度：最终截图时面板可见且有多人农场流水");
    }
    const char* shot = std::getenv("SLIME_SELFTEST_SHOT");
    if (shot && *shot) {
        if (grab().save(QString::fromLocal8Bit(shot)))
            std::fprintf(stderr, "[UI315] screenshot=%s\n", shot);
    }
    m_uiQuiet = false;
    if (fail == 0) {
        // v3.15.5.1：顶栏实时资源占用率
        if (m_w->resourceMonitor) {
            const QString rm = m_w->resourceMonitor->text();
            check(rm.contains(QStringLiteral("CPU")) && rm.contains(QStringLiteral("GPU")) &&
                      rm.contains(QStringLiteral("RAM")),
                  "resource monitor topbar shows CPU/GPU/RAM");
            check(rm.contains(QStringLiteral("本程序")),
                  "resource monitor labels CPU/GPU as this process (not system-wide)");
            check(m_resourceTimer && m_resourceTimer->isActive(), "resource monitor timer active");
            double sampleUs = -1.0;
            slime::ResourceUsage lastUsage;
            if (m_systemMetrics) {
                QElapsedTimer rt;
                rt.start();
                constexpr int kSamples = 5;
                for (int i = 0; i < kSamples; ++i) lastUsage = m_systemMetrics->sample();
                sampleUs = static_cast<double>(rt.nsecsElapsed()) / 1000.0 / kSamples;
            }
            check(sampleUs >= 0.0, "resource monitor sample is callable");
            check(lastUsage.cpuPercent <= 100.0 && lastUsage.gpuPercent <= 100.0 &&
                      lastUsage.ramPercent >= 0.0 && lastUsage.ramPercent <= 100.0,
                  "resource monitor process CPU/GPU and system RAM are in 0..100 range");
            std::printf("[UI315] resource-monitor: text='%s' timer_active=%d sample_us=%.2f\n",
                        rm.toUtf8().constData(), (m_resourceTimer && m_resourceTimer->isActive()) ? 1 : 0,
                        sampleUs);
        } else {
            check(false, "resource monitor label exists");
        }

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
    // v3.15.3：先跑一轮事件循环 —— 让构造阶段排队的「GPU 已启用则启动检测」定时器执行完，
    // 这样探针打印/断言的是真实启动检测结果（重启后 saved gpu.enabled 是否被识别）。
    QCoreApplication::processEvents(QEventLoop::AllEvents, 100);
    std::fprintf(stderr, "[MULTIPROBE] startup_gpu_status=%s config_gpu_enabled=%d appdir=%s\n",
                 (m_w->gpuStatus ? m_w->gpuStatus->text() : QStringLiteral("-")).toUtf8().constData(),
                 gpuEnabledFromConfig() ? 1 : 0,
                 QCoreApplication::applicationDirPath().toUtf8().constData());
    if (m_w->javaRadio) m_w->javaRadio->setChecked(true);
    onVersionChanged();
    if (m_w->seedEdit) m_w->seedEdit->setText(QString::fromUtf8(seed));
    if (m_w->farmRadio) m_w->farmRadio->setChecked(true);
    if (m_w->shapeSquareRadio) m_w->shapeSquareRadio->setChecked(true);
    updateSearchShapeEnabled();
    if (m_w->multiCenterX) m_w->multiCenterX->setValue(envInt("SLIME_MULTI_CENTER_X", 0));
    if (m_w->multiCenterZ) m_w->multiCenterZ->setValue(envInt("SLIME_MULTI_CENTER_Z", 0));
    // v3.15.2：探针单位与 UI 一致 —— 中心/搜索范围=主世界区块，收集范围=地狱格，预算=小时（毫小时）。
    if (m_w->multiSearchHalf) m_w->multiSearchHalf->setValue(envInt("SLIME_MULTI_SEARCH_HALF", 16));
    if (m_w->multiScatterHalf) m_w->multiScatterHalf->setValue(envInt("SLIME_MULTI_SCATTER_HALF", 8));
    if (m_w->multiPortalCount) m_w->multiPortalCount->setValue(envInt("SLIME_MULTI_K", 2));
    if (m_w->multiInfiniteTime) m_w->multiInfiniteTime->setChecked(false);
    if (m_w->multiTimeHours)
        m_w->multiTimeHours->setValue(envInt("SLIME_MULTI_HOURS_MILLI", 500) / 1000.0);
    // v3.15.x（perf-multi-farm）：探针可指定位置评估线程数（缺省沿用当前控件值=逻辑核心数）。
    if (m_w->threads && std::getenv("SLIME_MULTI_THREADS"))
        m_w->threads->setValue(envInt("SLIME_MULTI_THREADS", m_w->threads->value()));
    // v3.15.x（perf-multi-farm）：探针可指定算法档位（0=全量精确，1=快速全图）。
    if (m_w->multiMode) m_w->multiMode->setCurrentIndex(envInt("SLIME_MULTI_MODE", 0) == 0 ? 0 : 1);
    // v3.15.4（GPU 开关探针）：SLIME_MULTI_GPU 控制 GPU 主开关状态：
    //   0=强制关闭（默认，不探测）；1=开启并探测；2=先开启并探测，再取消勾选
    //   （复现/回归「关闭后仍使用 GPU」的审计场景）。
    const int multiGpuMode = envInt("SLIME_MULTI_GPU", 0);
    if (m_w->gpuCheck) {
        if (multiGpuMode == 0) {
            if (m_w->gpuCheck->isChecked()) m_w->gpuCheck->setChecked(false);
        } else {
            if (!m_w->gpuCheck->isChecked()) m_w->gpuCheck->setChecked(true);
            if (!m_gpuAvailable) ensureGpuScanOnce(true);
            if (multiGpuMode == 2 && m_w->gpuCheck->isChecked()) m_w->gpuCheck->setChecked(false);
        }
    }
    const bool multiGpuEnabledAtStart = m_w->gpuCheck && m_w->gpuCheck->isChecked();
    std::fprintf(stderr, "[MULTIPROBE] gpu_mode=%d gpu_enabled=%d gpu_available=%d gpu_obj=%d env_gpu=%d\n",
                 multiGpuMode, multiGpuEnabledAtStart ? 1 : 0, m_gpuAvailable ? 1 : 0,
                 m_gpuScan ? 1 : 0, envInt("SLIME_MULTI_GPU", 0));
    updateMultiFarmEstimate();
    std::fprintf(stderr, "[MULTIPROBE] estimate=%s\n",
                 m_w->multiEstimate ? m_w->multiEstimate->text().toUtf8().constData() : "-");
    const int timeoutMs = envInt("SLIME_MULTI_TIMEOUT_MS", 120000);
    std::fprintf(stderr,
                 "[MULTIPROBE] start seed=%s center=(%d,%d) chunks half=%d chunks scatter=%d nether "
                 "K=%d hours=%.2f threads=%d mode=%d\n",
                 seed, envInt("SLIME_MULTI_CENTER_X", 0), envInt("SLIME_MULTI_CENTER_Z", 0),
                 envInt("SLIME_MULTI_SEARCH_HALF", 16), envInt("SLIME_MULTI_SCATTER_HALF", 8),
                 envInt("SLIME_MULTI_K", 2), envInt("SLIME_MULTI_HOURS_MILLI", 500) / 1000.0,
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
    // v3.15.3（用户反馈：GPU 已启用但多人农场没用上）：GPU 使用字段 + 探针断言。
    //   * 精确档 + GPU 可用：gpuUsed/gpuScoreUsed 必须为 true（否则 UI_OK=0）；
    //   * 快速档 + GPU 可用：gpuRequested 必须为 true，且「实际使用」或「明确回退原因」至少一个；
    //   * GPU 不可用：SKIP（不因无 GPU 机器失败）；
    //   * GPU 未启用：不得请求/使用 GPU，且结果文本明确说明本次走 CPU。
    {
        // v3.15.4：用**主开关真实状态**判定期望（SLIME_MULTI_GPU=2 会先探测再取消勾选，
        //   此时必须按「已关闭」断言：不请求 GPU + 结果文本写 CPU）。
        const bool gpuWanted = multiGpuEnabledAtStart;
        const bool exactTier = !m_lastMultiGpuTierFast;
        std::fprintf(stderr,
                     "[MULTIPROBE] gpu_flags requested=%d used=%d score=%d tier=%s bitmap_cells=%lld "
                     "score_candidates=%lld topk=%d topk_pos=%lld topk_pool=%lld "
                     "weight=%d weight_cells=%lld local=%d local_pos=%lld "
                     "fast_eval=%d fast_eval_pos=%lld skip_reason='%s'\n",
                     m_lastMultiGpuRequested ? 1 : 0, m_lastMultiGpuUsed ? 1 : 0,
                     m_lastMultiGpuScoreUsed ? 1 : 0, m_lastMultiGpuTierFast ? "fast" : "exact",
                     static_cast<long long>(m_lastMultiGpuBitmapCells),
                     static_cast<long long>(m_lastMultiGpuScoreCandidates),
                     m_lastMultiGpuTopKUsed ? 1 : 0,
                     static_cast<long long>(m_lastMultiGpuTopKPositions),
                     static_cast<long long>(m_lastMultiGpuTopKPoolEntries),
                     m_lastMultiGpuWeightUsed ? 1 : 0,
                     static_cast<long long>(m_lastMultiGpuWeightCells),
                     m_lastMultiGpuLocalUsed ? 1 : 0,
                     static_cast<long long>(m_lastMultiGpuLocalPositions),
                     m_lastMultiGpuFastEvalUsed ? 1 : 0,
                     static_cast<long long>(m_lastMultiGpuFastEvalPositions),
                     m_lastMultiGpuSkipReason.toUtf8().constData());
        if (gpuWanted && exactTier && m_gpuAvailable) {
            const bool gpuProbeOk =
                m_lastMultiGpuRequested && m_lastMultiGpuUsed && m_lastMultiGpuScoreUsed &&
                m_lastMultiGpuWeightUsed;
            const QString report = m_w->resultView ? m_w->resultView->toPlainText() : QString();
            const bool gpuLineOk = report.contains(QStringLiteral("GPU："));
            // v3.18.5：候选池 top-K 的 GPU 使用必须如实披露（用了 → 候选池预筛行；
            // 未用 → 明确写出「候选池预筛未用 GPU」及原因），不能只写「GPU 已用于…」。
            const bool topKLineOk =
                m_lastMultiGpuTopKUsed
                    ? report.contains(QStringLiteral("多人候选池预筛"))
                    : report.contains(QStringLiteral("候选池预筛未用 GPU"));
            uiOk = uiOk && gpuProbeOk && gpuLineOk && topKLineOk;
            std::fprintf(stderr, "[MULTIPROBE] gpu_assert=%s report_gpu_line=%d\n",
                         (gpuProbeOk && gpuLineOk && topKLineOk) ? "PASS" : "FAIL",
                         gpuLineOk ? 1 : 0);
        } else if (gpuWanted && exactTier) {
            std::fprintf(stderr, "[MULTIPROBE] gpu_assert=SKIP (GPU adapter unavailable)\n");
        } else if (m_lastMultiGpuTierFast && gpuWanted) {
            // v3.15.5（fast-gpu）：快速全图档也有真实 GPU 路径（中等范围窗口得分表 / 全图局部瓦片）。
            //   GPU 可用：必须请求 GPU，且「实际使用」或「明确回退原因」二者必居其一（不静默、不伪造）；
            //   结果文本必须含 GPU 行。
            const QString report = m_w->resultView ? m_w->resultView->toPlainText() : QString();
            const bool disclosed = report.contains(QStringLiteral("GPU："));
            if (m_gpuAvailable) {
                const bool truthful = m_lastMultiGpuRequested &&
                                      (m_lastMultiGpuUsed || m_lastMultiGpuScoreUsed ||
                                       !m_lastMultiGpuSkipReason.isEmpty());
                uiOk = uiOk && disclosed && truthful;
                std::fprintf(stderr,
                             "[MULTIPROBE] gpu_assert=%s tier=fast requested=%d used=%d score=%d "
                             "fallback_reason=%d\n",
                             (disclosed && truthful) ? "PASS" : "FAIL",
                             m_lastMultiGpuRequested ? 1 : 0, m_lastMultiGpuUsed ? 1 : 0,
                             m_lastMultiGpuScoreUsed ? 1 : 0,
                             m_lastMultiGpuSkipReason.isEmpty() ? 0 : 1);
            } else {
                uiOk = uiOk && disclosed;
                std::fprintf(stderr,
                             "[MULTIPROBE] gpu_assert=SKIP tier=fast (GPU adapter unavailable)\n");
            }
        } else if (!multiGpuEnabledAtStart) {
            // v3.15.4（GPU 开关审计）：主开关关闭时，多人农场必须完全不请求/不使用 GPU，
            //   且结果文本明确说明本次走 CPU（不能静默）。
            const QString report = m_w->resultView ? m_w->resultView->toPlainText() : QString();
            const bool noGpuUse = !m_lastMultiGpuRequested && !m_lastMultiGpuUsed &&
                                  !m_lastMultiGpuScoreUsed;
            const bool cpuDisclosed = report.contains(QStringLiteral("未启用，本次使用 CPU"));
            uiOk = uiOk && noGpuUse && cpuDisclosed;
            std::fprintf(stderr,
                         "[MULTIPROBE] gpu_assert=%s (gpu disabled: requested/used must be 0) "
                         "cpu_disclosed=%d\n",
                         (noGpuUse && cpuDisclosed) ? "PASS" : "FAIL", cpuDisclosed ? 1 : 0);
        } else {
            std::fprintf(stderr, "[MULTIPROBE] gpu_assert=N/A (gpu=%d tier=%s)\n", gpuWanted ? 1 : 0,
                         m_lastMultiGpuTierFast ? "fast" : "exact");
        }
    }

    if (m_map) {
        const auto overlay = m_map->multiFarmOverlay();
        const auto& ub = m_map->multiFarmUnionBoundary();
        uiOk = uiOk && overlay.active && !overlay.windows.empty() && !ub.boundary.empty();
        std::fprintf(stderr,
                     "[MULTIPROBE] MAP overlay=%d windows=%zu portals=%zu tools=%zu unionComponents=%d "
                     "unionSegments=%zu unionFill=%zu\n",
                     overlay.active ? 1 : 0, overlay.windows.size(), overlay.portalCenters.size(),
                     overlay.tools.size(), ub.componentCount, ub.boundary.size(), ub.fill.size());
    } else {
        uiOk = false;
    }
    if (m_progressStream) {
        const QString streamText = m_progressStream->allText();
        const bool streamOk = streamText.contains(QStringLiteral("多人农场开始")) &&
                              streamText.contains(QStringLiteral("多人农场结束"));
        uiOk = uiOk && streamOk;
        std::fprintf(stderr, "[MULTIPROBE] PROGRESS_STREAM ok=%d lines=%d\n", streamOk ? 1 : 0,
                     m_progressStream->lineCount());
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
            // v3.15.4：图案搜索探针需要有效图案（1×1 绿色 = 只要求该区块是史莱姆区块）。
            slime::Pattern probePattern(1, 1);
            probePattern.set(0, 0, slime::CellState::Green);
            m_pattern = probePattern;
            m_patternSet = true;
            // 方向锁定 = 单变体，图案 GPU 流式只在该模式启用（与产品默认一致地可测）。
            const bool unlockProbe = qEnvironmentVariableIsSet("SLIME_PROBE_UNLOCK");
            if (m_w->lockDir) m_w->lockDir->setChecked(!unlockProbe);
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
        // v3.15.4（GPU 开关探针）：SLIME_PROBE_GPU 控制 GPU 主开关状态：
        //   0=强制关闭（默认，不探测）；1=开启并探测；2=先开启并探测，再取消勾选
        //   （复现/回归「关闭后仍使用 GPU」的审计场景）。
        const int searchGpuMode = envInt("SLIME_PROBE_GPU", 0);
        if (m_w->gpuCheck) {
            if (searchGpuMode == 0) {
                if (m_w->gpuCheck->isChecked()) m_w->gpuCheck->setChecked(false);
            } else {
                if (!m_w->gpuCheck->isChecked()) m_w->gpuCheck->setChecked(true);
                ensureGpuScanOnce(m_gpuProbeDone && !m_gpuAvailable);
                if (searchGpuMode == 2 && m_w->gpuCheck->isChecked()) m_w->gpuCheck->setChecked(false);
            }
        }
        const bool searchGpuEnabledAtStart = m_w->gpuCheck && m_w->gpuCheck->isChecked();
        if (m_w->minX) m_w->minX->setValue(-range);
        if (m_w->maxX) m_w->maxX->setValue(range);
        if (m_w->minZ) m_w->minZ->setValue(-range);
        if (m_w->maxZ) m_w->maxZ->setValue(range);
        const int timeout = envInt("SLIME_PROBE_TIMEOUT_MS", 600000);
        std::fprintf(stderr,
                     "[SEARCHPROBE] start version=%s seed=%s ui=%s range=%d threads=%d target=%d "
                     "gpu_mode=%d gpu_enabled=%d gpu_available=%d gpu_obj=%d cache=%d timeout_ms=%d\n",
                     probeBedrock ? "bedrock" : "java", seed, strictMode ? "pattern" : "farm",
                     range, m_w->threads ? m_w->threads->value() : 0,
                     m_w->targetCount ? m_w->targetCount->value() : 0, searchGpuMode,
                     searchGpuEnabledAtStart ? 1 : 0, m_gpuAvailable ? 1 : 0, m_gpuScan ? 1 : 0,
                     useCache ? 1 : 0, timeout);
        startSearch();
        // 注入决策在 startSearch() 内同步完成（工作线程启动前）：关掉 GPU 后必须没有注入。
        const bool searchGpuInjected = m_lastSearchGpuInjected;
        std::fprintf(stderr, "[SEARCHPROBE] gpu_injected=%d gpu_enabled_at_start=%d\n",
                     searchGpuInjected ? 1 : 0, searchGpuEnabledAtStart ? 1 : 0);
        if (!searchGpuEnabledAtStart && searchGpuInjected) {
            std::fprintf(stderr,
                         "[SEARCHPROBE] FAIL: GPU 主开关未启用，图案搜索仍注入了 GpuScan（关闭后仍走 GPU）\n");
        }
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
        const QString searchSummary = processSummaryText(m_lastOutcome);
        const bool gpuGateOk = searchGpuEnabledAtStart || !searchGpuInjected;
        const bool cpuDisclosed = searchSummary.contains(QStringLiteral("CPU"));
        std::fprintf(stderr, "[SEARCHPROBE] gpu_assert=%s cpu_disclosed=%d\n",
                     (gpuGateOk && (searchGpuEnabledAtStart || cpuDisclosed)) ? "PASS" : "FAIL",
                     cpuDisclosed ? 1 : 0);
        return (finished && gpuGateOk && (searchGpuEnabledAtStart || cpuDisclosed)) ? 0 : 1;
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
    const int probeSim = envInt("SLIME_PROBE_SIM", 8);
    if (m_w->simDistance) m_w->simDistance->setValue(std::clamp(probeSim, 4, 12));
    m_settings.bedrockSimulationDistance = std::clamp(probeSim, 4, 12);
    // v3.15.4（GPU 开关探针）：SLIME_RING_GPU 控制 GPU 主开关状态：
    //   0=保持/切到关闭（不探测）；1=开启并探测（默认，兼容旧行为）；
    //   2=先开启并探测，再取消勾选（复现/回归「关闭后仍使用 GPU」的审计场景）。
    const int ringGpuMode = envInt("SLIME_RING_GPU", 1);
    if (m_w->gpuCheck) {
        if (ringGpuMode == 0) {
            if (m_w->gpuCheck->isChecked()) m_w->gpuCheck->setChecked(false);
        } else {
            if (!m_w->gpuCheck->isChecked()) m_w->gpuCheck->setChecked(true);
            ensureGpuScanOnce(m_gpuProbeDone && !m_gpuAvailable);
            if (ringGpuMode == 2 && m_w->gpuCheck->isChecked()) m_w->gpuCheck->setChecked(false);
        }
    }
    if (m_w->minX) m_w->minX->setValue(-range);
    if (m_w->maxX) m_w->maxX->setValue(range);
    if (m_w->minZ) m_w->minZ->setValue(-range);
    if (m_w->maxZ) m_w->maxZ->setValue(range);
    m_lastAfk.clear();
    m_lastRingGpuInjected = false;
    const bool ringGpuEnabledAtStart = m_w->gpuCheck && m_w->gpuCheck->isChecked();
    std::fprintf(stderr, "[PROBE] start version=%s seed=%s mode=%d inner=%d outer=%d target=%d range=%d gpu_mode=%d gpu_enabled=%d gpu_available=%d gpu_obj=%d\n",
                 probeBedrock ? "bedrock" : "java", seed, mode, inner, outer, target, range,
                 ringGpuMode, ringGpuEnabledAtStart ? 1 : 0, m_gpuAvailable ? 1 : 0,
                 m_gpuScan ? 1 : 0);
    runRingSearch();
    // 注入决策在 runRingSearch() 内同步完成（工作线程启动前）：取消勾选后必须没有注入。
    const bool ringGpuInjected = m_lastRingGpuInjected;
    std::fprintf(stderr, "[PROBE] gpu_injected=%d gpu_enabled_at_start=%d\n",
                 ringGpuInjected ? 1 : 0, ringGpuEnabledAtStart ? 1 : 0);
    if (!ringGpuEnabledAtStart && ringGpuInjected) {
        std::fprintf(stderr,
                     "[PROBE] FAIL: GPU 主开关未启用，环形搜索仍注入了 GpuScan（关闭后仍走 GPU）\n");
    }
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
    const bool gpuGateOk = ringGpuEnabledAtStart || !ringGpuInjected;
    return (ok && gpuGateOk) ? 0 : 1;
}
