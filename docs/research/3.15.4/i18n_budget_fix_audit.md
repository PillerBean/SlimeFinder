# v3.15.4 多人农场时间预算小数修复 + 多语言（i18n）审计

- 分支 / 工作区：`i18n-budget-3154`（worktree `D:\DeepSeek harness\MV\work\multi-farm\i18n-budget3154`，base `ec390ab`，v3.15.4 开发版）
- 日期：2026-12-05
- 范围（用户两项反馈）：
  1. 多人农场「时间预算」无法调整到小数第二位；
  2. 多语言纠错：把多人农场结果/状态/流水等用户可见中文迁入语言包，并审计 en-US / zh-TW 的 CJK 残留、未翻译、繁体错字、占位符/公式问题。

## 1. 时间预算第二位小数（用户反馈 1）

### 1.1 复现

`src/gui/mainwindow/MainWindowBuildUi.inc` 原实现：

```cpp
QDoubleSpinBox* multiTimeHours = new QDoubleSpinBox(...);
setRange(0.1, 1000000.0); setDecimals(2); setSingleStep(0.5);
setKeyboardTracking(false);
```

`QDoubleSpinBox::stepBy()`（箭头/滚轮/上下键）固定加 `singleStep`，所以：

| 操作 | 旧值 → 新值 |
|---|---|
| 从 1.00 按 ↑ | 1.00 → **1.50** |
| 键入 1.25 后按 ↑ | 1.25 → **1.75** |
| 想用箭头得到 1.01 / 1.25 / 2.34 | **不可能**（永远落在 0.5 的倍数上） |

GUI 自检对照（`[UI315] decimal-spin-legacy: up_from_1.00=1.50 typed_1.25_up=1.75`）复现了用户描述。

### 1.2 修复

- `multiTimeHours`：`decimals=2`，`singleStep=0.5 → 0.01`；范围下限 `0.1 → 0.01` 小时（36 秒），
  因此 0.05 小时（3 分钟）这类几分钟级预算也可输入（核心只要求 `budgetMs > 0`）；
- 小数格式固定为 C locale（小数点恒为 `.`）：结果文本/日志同口径，逗号小数地区不会把 `1.25` 读成 `125`；
- 保留 `keyboardTracking=false` 语义：键入过程中不反复触发 `valueChanged`，回车/失焦才提交；
- 同类问题一并修复（全是「步长 > 显示精度」）：
  | 控件 | 旧 | 新 |
  |---|---|---|
  | 时间预算（decimals=2） | step 0.5 | **0.01**（范围 0.01~1e6） |
  | 模拟上界 q（decimals=2） | step 0.25 | **0.01**（0.10~25.00 不变） |
  | 最小密度（decimals=3） | step 0.05 | **0.001**（0~1 不变） |

  统一由 `initDecimalSpin()`（MainWindowBuildUi.inc）配置，避免以后新增小数控件再踩同一坑。

### 1.3 验证（GUI offscreen 自检，zh）

```text
[UI315] decimal-spin: step=0.01 typed=[1.01/1.25/2.34/0.05] up=1.02 down2=1.00 typed125up=1.26
[UI315] decimal-spin-legacy: up_from_1.00=1.50 typed_1.25_up=1.75
[UI315] ALL PASS
```

自检覆盖：1.01 / 1.25 / 2.34 / 0.05 键入解析；1.01 ↑→1.02、↓×2→1.00；键入 1.25 后 ↑→1.26；
q：5.13 键入、↑→5.14；最小密度：0.301 键入、↑→0.302；locale 小数点为 `.`。

## 2. 多语言纠错（用户反馈 2）

### 2.1 迁移：多人农场结果/状态/流水正文

此前 `MainWindowMultiFarm.inc` 的结果正文（搜索中实时列表 + 最终结果 + 状态/GPU/档位行）、
搜索占位正文、已运行/失败状态、GUI 侧错误文案均为硬编码中文，英文/繁体界面会出现
「英文框架 + 中文正文」混排（3.15.3 审计已记录为既有债务）。本次全部迁入语言包：

- 新增 40 个 key：`ui.multiFarm.result.*`（正文全部行）、`ui.multiFarm.error.*`、
  `ui.multiFarm.alreadyRunning/failedStatus`；zh-CN 值与旧硬编码文本逐字一致（用户措辞与
  既有自检断言不受影响），zh-TW / en-US 为正式翻译；
- 迁移的正文：结果标题/得分/模拟上界三行/有效覆盖/同分方案/搜索中心/工具人层/收集范围/
  传送门列表/挂机点列表/说明/档位/GPU 行/取消/预算到期/完成状态；
- worker 线程不再直接读取语言包：`群系地图初始化失败`、`多人农场核心异常` 在 GUI 线程取好
  文案后捕获进线程（避免将来切换语言与后台线程并发读写文案表）；
- GUI 生成的缓存占用提示也一并本地化：`ui.cache.busy.delete/import/clear`、`ui.cache.clearFailed`
  （此前是 QMessageBox 硬编码中文，属正常流程用户可见文案）；
- 未翻译（按任务要求刻意保留）：`Logger/IncidentLog/fprintf` 诊断日志、GUI 自检断言消息。

### 2.2 审计发现并修复的其它文案问题

| 问题 | 修复 |
|---|---|
| en-US `ui.5d620800ad53` 公式错：`searched within %1×1 chunks`（应为 %1×%1 区块） | 改为 `%1×%1` |
| en-US `ui.44f41848ac07` 语法/措辞：`more gains little` | 改为 `above %2 the gains are limited` |
| 多人农场结果正文硬编码中文 | 见 2.1（40 keys） |
| 缓存占用类 QMessageBox 硬编码中文 | 见 2.1（4 keys） |

审计结论（脚本 + 人工复核）：

- en-US 含 CJK：**0** 条；
- zh-TW 含简体专用字：**0** 条（用 OpenCC `s2t` 辅助扫描 1372 条差异值 + 131 条相同值，
  31 条差异全部为繁异体归一（群/羣、游/遊、核/覈、分佈…）或 OpenCC 过度转换，无简体残留）；
- zh-CN / zh-TW 完全相同的 30 条：逐条复核为「简繁同形字」组成（如「全屏方式」「未知命令」），合法；
- en-US / zh-CN 完全相同的 3 条：`GPU`、`—`、`  #%1  (%2, %3, %4)`，符号/格式行，合法；
- 占位符编号集合三语一致；无「直接 setText/setToolTip 未 `.arg()`」的裸 `%N`（门禁见下）。

### 2.3 检查器强化（scripts/qa/check_ui_text.py）

在原规则（三语 key 集合一致/非空、en CJK、占位符集合一致、硬编码性能倍数、help 资源）之上新增：

1. **zh-TW 简体专用字**门禁（保守字集，避免误报合法繁体）；
2. **源码引用 key 必须存在**（扫描 `src/gui`、`src/app` 的 `slime::ui::t("ui....")`，
   当前引用 1248 个 key 全部存在）；
3. **裸占位符门禁**：`setText/setToolTip/setWindowTitle/setPlaceholderText` 直接传入带 `%N`
   的文案且调用链里没有 `.arg()` 即失败（v3.15.3 「tooltip 显示裸 %1」的回归门禁）。

运行结果：

```text
UI text check OK: 1543 keys x 3 languages; 1248 referenced keys present; help assets present
```

（key 总数 1503 → 1543，三套语言 key 集合一致。）

### 2.4 英文 / 繁体走查（offscreen 截图 + 探针报告）

自检语言固定中文的结构断言不变；本次给自检加 `SLIME_SELFTEST_LANG=en|zh-TW` 环境变量做
布局走查（只影响自检模式）：

| 语言 | 走查结果 |
|---|---|
| en-US | 布局断言全部通过（无横向滚动条/标签不裁剪）；29 条 FAIL 全部是「断言写死中文字符串」导致，无布局失败；多人农场面板/结果正文全英文、正常换行；截图见 `build/i18n_shots_en/` |
| zh-TW | 同上 29 条 FAIL（繁体断言不匹配简体断言字符串），无布局失败；面板/结果正文全繁体；截图见 `build/i18n_shots_zh-TW/` |
| zh-CN | `[UI315] ALL PASS`（基线，见 3.1） |

另用 `SLIME_MULTI_PROBE=1` 以 config 语言 en / zh-TW 各跑一次真实小范围多人农场搜索，抓取结果正文：
英文/繁体正文完整、无中文/简体残留（证据 `docs/research/3.15.4/evidence/multi_probe_report_en.txt`
与 `multi_probe_report_zh-TW.txt`，探针对应的整窗截图在 `build/i18n_shots_*/multi_probe_report_*.png`）。

## 3. 验证汇总

| 项目 | 命令 | 结果 |
|---|---|---|
| 构建 | `scripts\build\build.cmd` | exit 0（128 目标，含 SlimeFinder.exe） |
| 单元测试 | `build\slime_tests.exe --unit` | 「单元测试全部通过 ✔」 |
| 内核/集成/多农场 | `slime_kernel_tests`、`slime_i18n_tests`、`slime_multi_farm_tests`、`_fast_tests`、`_stream_tests`、`_prune_tests`、`_prune_equiv_tests`、`_predictor_tests`、`_tools_tests`、`slime_search_job_tests`、`slime_hit_estimate_tests`、`slime_probability_model_tests` | 全部 OK |
| GUI 自检（zh，offscreen） | `scripts\qa\gui_selftest.ps1` | `[UI315] ALL PASS`（exit 0） |
| 多人农场探针（zh） | `SLIME_MULTI_PROBE=1`（16 区块/8 地狱格/K=2/1.25h） | `UI_OK=1`，REPORT/PROGRESS_STREAM ok=1 |
| 多人农场探针（en/zh-TW 正文） | config 语言 en / zh-TW 后同参数 | 正文全量翻译，无 CJK/简体残留（探针断言按中文写死，故其 UI_OK 预期为 0） |
| UI 文案检查 | `py -3 scripts\qa\check_ui_text.py` | OK: 1543 keys × 3 语言、1248 引用 key 全存在 |

全量回归 `scripts\qa\run_all_tests.ps1 -SkipGui`（21:12 起）：构建 / 单元 / SIMD / 集成 /
探针全部通过；**唯一失败步骤是「参考对拍」**，原因是本 worktree 缺少未跟踪的参考程序
`tests/reference/SlimeChecker.exe`（主工作区有该文件，历史版本即如此，不是本次改动引入）。
用主工作区的同版本参考程序复跑：

```text
py -3 tests\reference\verify_against_reference.py <主工作区>\tests\reference\SlimeChecker.exe build\slime_tests.exe
===== 汇总：通过 91 项，失败 0 项 =====
```

证据：`docs/research/3.15.4/evidence/regression_summary.txt`。


## 4. 改动文件

- `src/gui/mainwindow/MainWindowBuildUi.inc`：小数输入统一配置 + 三处步长/范围/locale 修复
- `src/gui/mainwindow/MainWindowMultiFarm.inc`：多人农场结果/状态/错误正文迁入语言包（40 keys 使用点）
- `src/gui/mainwindow/MainWindowServices.inc`：缓存占用提示 3 条 + 清空失败兜底迁入语言包
- `src/gui/mainwindow/MainWindowSelfTest315.inc`：新增小数输入回归断言 + 旧实现对照证据 + 打印
- `src/gui/mainwindow/MainWindow.cpp`：自检语言环境变量 `SLIME_SELFTEST_LANG`（仅自检模式）
- `assets/i18n/{zh-CN,zh-TW,en-US}.json`：新增 40 keys；en 公式/措辞修正 2 处
- `scripts/qa/check_ui_text.py`：新增 zh-TW 简体字/引用 key/裸占位符门禁
- `scripts/qa/scan_cjk_literals.py`：新增 CJK 字符串字面量审计工具（排除注释/自检，供人工复核）
- `docs/localization.md`：三语约定、检查器门禁、自检语言走查、已知边界更新

## 5. 剩余债务（本次未做）

1. **核心引擎错误字符串**：按项目规则属于内部诊断，**固定简体中文，不要求多语言**；
   不属于 i18n 债务。GUI 只翻译外层「搜索失败」前缀，原始错误正文不翻译（类似 `CacheZipImportDialog`
   的 `localizedZipError` 映射），属跨模块改造，本次未动。
2. 语言包内约 200 个历史遗留 key 未被源码引用（旧版本文案），未清理（不影响功能与检查器）。
3. 运行中切换语言后，已生成的多人农场结果正文不会就地重译（下一次搜索会用新语言重新生成）；
   与其它运行时文本的行为一致。
4. 程序级 `QApplication::setApplicationName` 品牌名保持中文（窗口标题走语言包）。
