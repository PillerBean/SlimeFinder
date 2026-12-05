# v3.15.3 多语言（i18n）适配审计

- 分支 / 工作区：`audit-cpu-i18n3153`（base `20683f7`，v3.15.3 开发版）
- 日期：2026-12-05
- 范围：v3.15.2 发布点（`ecd6235`，含 `7ede467` sim-upper 功能）之后到 `20683f7` 的新增字符串，
  重点是「模拟上界（sim-upper）」UI/结果/进度文案，以及并行分支带来的预算/性能相关文案。
- 结论：**3.15.3 新增字符串三语齐全；发现并修复 1 处占位符未格式化的新文案**
  （进度条 tooltip 直接显示 `%1%`）；未发现新增的硬编码中文用户文案。
  多人农场结果正文的既有硬编码中文（3.15.0 引入）按任务要求不做大规模迁移，仅记录为限制。

## 1. 检查器结果

```text
py -3 scripts\qa\check_ui_text.py
UI text check OK: 1511 keys x 3 languages; help assets present
```

`check_ui_text.py` 覆盖：zh-CN / zh-TW / en-US 键集合一致、值非空、en-US 不含 CJK、
`%N` 占位符与中文基准一致、help 资源存在。修复后 1511 keys × 3 语言通过。

## 2. 新增 3.15.3 字符串（sim-upper）

`7ede467` 新增 17 个 `ui.multiFarm.sim.*` 键（`d0d6800` 又统一改了分组标题），
三语均存在且语义一致：

| 键 | zh-CN | zh-TW | en-US |
|---|---|---|---|
| `sim.title` | 模拟上界（未标定） | 模擬上界（未標定） | Simulated upper bound (uncalibrated) |
| `sim.q` / `sim.qTip` | 模拟上界存在概率 / 概率解释 | 模擬上界存在機率 / 機率解釋 | Simulated upper-bound existence probability / … |
| `sim.dash` | — | — | — |
| `sim.upper` | 模拟上界：%1 | 模擬上界：%1 | Simulated upper bound: %1 |
| `sim.ratio` | 当前最优/模拟上界：%1% | 目前最佳/模擬上界：%1% | Current best / simulated upper bound: %1% |
| `sim.previous` | 较上次最优：%1 | 較上次最佳：%1 | Change vs previous best: %1 |
| `sim.first` / `sim.improvement` / `sim.tie` | 首次 / +%1%（+%2 分）/ 同分 | 首次 / +%1%（+%2 分）/ 同分 | first / +%1% (+%2 points) / tie |
| `sim.gap` / `sim.gapEmpty` | 剩余差距：%1%（约 %2 分）/ 剩余差距：— | 剩餘差距：%1%（約 %2 分）/ 剩餘差距：— | Remaining gap: %1% (~%2 points) / Remaining gap: — |
| `sim.warning` | 模拟口径超出，需标定 | 模擬口徑超出，需標定 | Outside the simulation basis; calibration required |
| `sim.model` / `sim.modelTip` | 模拟模型：参考模型 · 未标定 ⓘ / 解释 | 模擬模型：參考模型 · 未標定 ⓘ / 解釋 | Simulation model: reference model · uncalibrated ⓘ / … |
| `sim.resultUpper` | 模拟上界（q=%1%）：%2 | 模擬上界（q=%1%）：%2 | Simulated upper bound (q=%1%): %2 |
| `sim.streamBest` | 模拟上界：当前最优/模拟上界 %1%，较上次最优 %2 | 模擬上界：目前最佳/模擬上界 %1%，較上次最佳 %2 | Simulated upper bound: current best / bound %1%, vs previous best %2 |

- zh-TW 均为繁体用词（模擬/標定/機率/較/剩餘），未遗留简体；
- en-US 无 CJK（检查器硬门禁）；
- 占位符个数与 zh-CN 基准一致（检查器逐键比较）。
- 代码引用核对：`src/` 下 1216 个不同的 `ui::t("…")` 键在三个语言包中全部存在
  （唯一「缺失」是 `UiStrings.h` 注释里的示例 `ui....`，非真实键）。

## 3. 占位符 / 未翻译值检查

1. `ui.multiFarm.sim.ratio` 被用作进度条 tooltip 时没有 `.arg()`：
   `MainWindowBuildUi.inc` 原为 `setToolTip(ui::t("ui.multiFarm.sim.ratio"))`，
   用户悬停会看到字面量「当前最优/模拟上界：%1%」/「Current best / simulated upper bound: %1%」。
   **已修复**：新增 `ui.multiFarm.sim.ratioTip`（三语，无占位符）并改用它。
2. 其余新增 `ui.multiFarm.sim.*` 使用点的 `.arg()` 数量与占位符一一对应；
   selftest 内 `.section("%1")` 是测试自检用（非用户可见）。
3. 未发现 en-US 中夹带中文、或 zh-TW 中夹带简体新增值。

## 4. 新增硬编码中文审计（since v3.15.2）

对 `ecd6235..HEAD` 的 `src/gui`、`src/app`、`src/i18n`、`src/core` 增量扫描：

- 新增含中文行 205 行，其中注释 104 行、诊断/自检（`check()`/`fprintf`/日志）23 行；
- 其余 31 行全部位于 `MainWindowSelfTest315.inc`，内容是 GUI 自检断言消息与
  「用中文基准校验中文 UI 文案」的断言字符串。自检模式固定用中文构建界面
  （`MainWindow.cpp`：`selftestMode ? "zh"`），且 `check_ui_text.py` 明确允许诊断字符串；
  因此**不构成产品 i18n 缺陷**。
- **未发现新增的用户可见硬编码中文**：3.15.3 的 sim-upper 面板、结果三行、进度流水
  全部走 `slime::ui::t(...)`。

## 5. 英文 / 繁体 GUI 走查（offscreen 截图）

产品语言在启动时读 `config.json settings.language`；GUI 自检为稳定性固定 zh。
本次用**临时**环境变量把 selftest 语言强制为 `en` / `zh-TW`（仅审计用，已回退未提交），
offscreen 跑自检并抓取 `SLIME_UI315_SHOT_DIR` 截图（模拟上界面板 + 全窗口）：

| 语言 | 截图 | 观察 |
|---|---|---|
| en-US | `build/i18n_shots_en5/ui315_08_multi_sim_upper.png`、`ui315_08b_*.png` | 面板/结果三行/进度流水均为英文：Simulated upper bound: 14742.63 / Current best / simulated upper bound: 92.47% / Change vs previous best: +128.19% (+7658.73 points) / Remaining gap: 7.53% (~1109.53 points)；未出现 `%1` 字样、无文字截断 |
| zh-TW | `build/i18n_shots_zh-TW/ui315_08_multi_sim_upper.png`、`ui315_08b_*.png` | 模擬上界：14742.63 / 目前最佳/模擬上界：92.47% / 較上次最佳：+128.19%（+7658.73 分）/ 剩餘差距：7.53%（約 1109.53 分）；繁体无误、无截断 |
| zh-CN | `build/i18n_shots_zh/ui315_08_*.png` | 基线对照正常 |

说明与限制：

- 全窗口 800×800 下，英文左栏因文案更长而变宽，挤占中间地图区（截图可见）；
  自检后面把窗口 resize 到 1280×860 再截布局图，正常窗口尺寸下未见截断/重叠。
  这属于「小窗口 + 长英文」的布局挤压，不是文案缺失。
- 多人农场**结果正文**（得分/同分方案/工具人坐标等，3.15.0 既有实现）仍为硬编码中文，
  在英文界面会与本地化的 sim-upper 三行混排（截图可见「多人农场结果」+ 英文模拟上界行）。
  按任务要求不做大规模迁移，记录为既有 i18n 债务。
- en 自检中 23 条 FAIL 均为自检断言按中文子串写死导致（自检本身设计为 zh 专用），
  与产品多语言无关；zh 自检 0 FAIL。

## 6. 本次修复清单（低风险）

| 文件 | 改动 |
|---|---|
| `assets/i18n/zh-CN.json` | 新增 `ui.multiFarm.sim.ratioTip` |
| `assets/i18n/zh-TW.json` | 新增 `ui.multiFarm.sim.ratioTip` |
| `assets/i18n/en-US.json` | 新增 `ui.multiFarm.sim.ratioTip` |
| `src/gui/mainwindow/MainWindowBuildUi.inc` | 进度条 tooltip 改用 `ratioTip`（不再显示裸 `%1`） |

## 7. 复现

```powershell
py -3 scripts\qa\check_ui_text.py
# GUI 自检（中文）：scripts\qa\gui_selftest.ps1（offscreen，GPU 关）
# 英文/繁体走查：临时给 selftest 语言加环境变量覆盖后抓 SLIME_UI315_SHOT_DIR 截图（审计用，未提交）
```
