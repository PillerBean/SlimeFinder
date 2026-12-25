# 多传送门农场搜索正式化：实施记录（2026-12-25）

状态：**已按用户确认的 5 项决策落地（P0 + P1）**；未改搜索/评分算法，未改版本号，未发布 Release。
对应规划：[multi_farm_formalization_plan.md](../planning/multi_farm_formalization_plan.md)

后续 GPU 修复（精确档候选池 top-K 内核 / 窗口表行 RMQ）：见
[multi_farm_gpu_topk_2026-12-25.md](multi_farm_gpu_topk_2026-12-25.md)。

用户确认的决策：

1. 多人模式 **隐藏** 下方通用“搜索范围”卡。
2. 接受 **P0（可滚动文本）→ P1（结构化方案卡片）** 分两步正式化；本次两步一起落地。
3. 同意多人模式移除 `最多找几个`（`targetCount` 对多人无效）。
4. 多人第一轮不做“附近/局部/全局/世界”预设。
5. 地图联动作为加分项——本次已实现“在地图查看”切换并列方案。

## 1. 界面结果

### 设置列：去掉重复范围、修掉重叠

| 截图 | 内容 |
|---|---|
| ![](multi_farm_formalization/settings_top.png) | 多传送门模式顶部：`农场规划` 只保留模式选择与说明；独立 `搜索范围` 卡（中心 X/Z、搜索半径、收集半径）；通用单人范围卡已隐藏 |
| ![](multi_farm_formalization/settings_bottom.png) | 左列下半：`传送门与时间预算`、`搜索方式与预估`；估算面板按内容自适应高度，左列出现滚动条，无重叠/裁切 |
| ![](multi_farm_formalization/settings_en.png) | 英文设置列（1280×860），长文案换行正常；英文提示过长时省略号而不是溢出 |

主要改动：

- 多人使用自己的 `搜索范围` 卡：`搜索中心 X/Z`（区块）、**`搜索半径`**（原“搜索半区”，区块）、`收集半径`（地狱格）；下方给出换算/约束说明（`128 区块 = 2048 方块`、收集半径 ≤ 搜索半径×2）。
- 单人/图案仍使用原 `搜索范围` 卡（范围大小、预设、起点、最多找几个）；仅 `searchMode !== 2` 时显示。
- 多人 `农场规划` 卡不再塞入所有字段；拆为 `搜索范围`、`传送门与时间预算`、`搜索方式与预估` 三张短卡。
- 移除 `多传送门 · BETA` 与 BETA 测试提示；`耗时预测` chip 在多人模式隐藏（本来就“不提供耗时预测”，避免误显示）；多人 `混合上界` 估算面板从固定 152 改成按内容自适应高度。
- `AppCard` 去掉 `contentColumn.Layout.fillHeight`，内容高度由真实 `implicitHeight` 决定；`Flickable.contentHeight` 改绑 `configColumn.implicitHeight`；左列增加可见滚动条；`configColumn.width` 改绑 Flickable 视口宽度，修复长英文文案把内容撑宽导致右侧裁切。
- **重要预存 bug 修复**：QML 原来直接调用 `backend.setMultiSearchHalf(...)` / `setMultiCenterX(...)` / `setMultiSimQ(...)` / `setBedrockSimDistance(...)` / `setMinCoverage...`，但这些 setter 不是 `Q_INVOKABLE`，实际会报 `TypeError: ... is not a function`。现已全部标为 `Q_INVOKABLE`；多人字段、模拟 q、基岩模拟距离、Advanced 覆盖参数现在都能真正写回。
- `multiSimWarning` getter 之前不检查标签隐藏状态，空闲时也会显示“模拟口径超出，需标定”；已修正。

### 结果区：可滚动结构化卡片 + 完整报告

| 截图 | 内容 |
|---|---|
| ![](multi_farm_formalization/results_cards.png) | 完成态：摘要头（方案数、最优分、模式、搜索时快照条件）+ 方案卡片 |
| ![](multi_farm_formalization/results_plan2_map.png) | 点击方案 #2 的“在地图查看”：选中态切换，地图 overlay 切到方案 #2 |
| ![](multi_farm_formalization/results_full_report.png) | “完整报告”：ScrollView 中的原始报告（包含模拟上界、GPU 诊断、每方案坐标等全部原文） |
| ![](multi_farm_formalization/results_stale_banner.png) | 搜索后修改参数：左列已是 17 区块，卡片仍显示旧快照 16 区块，并出现“参数已修改”提醒 |
| ![](multi_farm_formalization/results_cards_en.png) | 英文结果卡片（C++ ui.* 与 QML 均英文） |

主要改动：

- 新增 `MultiFarmResultView.qml`（摘要头 + ListView + ScrollView + 状态/复制反馈）与 `MultiFarmPlanCard.qml`（单个方案卡片）。
- `QmlUiBridge` 新增：
  - `QVariantList multiPlans`：每方案得分、小方形范围文本、传送门列表（nether/over 坐标 + `/tp @s x ~ z` 指令）、假人列表（x/y/z + `/tp @s x y z`）、覆盖统计文本、不完整警告文本、`toolsHeaderText` 等；
  - `QVariantMap multiResultMeta`：状态、方案数、用时、搜索时快照的中心/半径/收集半径/门数/模式/种子/版本/世界类型、条件文本、最优分、`stale` 标记；
  - `Q_INVOKABLE copyText`、`focusMultiPlan`。
- 结果区头部：`搜索中…` / `N 个方案 · 最优 X 分` / `… · 已取消` / `… · 预算到期` / `搜索失败` / `未找到方案`；不再把多人结果显示成“结果 0 个 / 还没有结果”。
- 方案卡片：
  - 得分、小方形范围、覆盖摘要；不完整覆盖时红字警告；
  - 传送门：`地狱 (x,z) → 主世界 (ox,oz)`，行内“复制地狱 / 复制主世界”，复制为 `/tp @s x ~ z`（保留当前 Y；不编造传送门高度）；
  - 假人：`(x, y, z)` + “复制 tp”（精确 `/tp @s x y z`）；
  - 每个方案“在地图查看”：切换地图 overlay/视野到该方案；按钮变为“地图显示中”；选中卡片高亮。
- 结果区：
  - `ListView` 可滚动，带垂直滚动条；固定摘要头（方案数/分数/条件/过期提醒）不随列表滚走；
  - “复制全部”复制当前 `resultReport` 全文（已用剪贴板实测 1087 字节，以“多人农场结果”开头）；
  - “完整报告 / 方案卡片”切换原始报告（`ScrollView` + `TextArea`）与结构化卡片；失败/无方案/取消无方案时自动显示报告文本；
  - 保留 `resultReport` 作为全信息兜底（模拟上界、GPU 诊断、说明、状态等）。
- **搜索时快照**：`m_multiResultCenterX/Z`、`SearchHalf`、`ScatterHalf`、`PortalCount`、`SearchMode`、`WorldGenType`、`SingleBiomeId`、`ElapsedMs`、`State`。报告/卡片/地图联动都使用开始搜索时的值（此前完成时读取表单，存在被改值后语义错位）。
- **过期提示**：结果生成后若用户修改中心/半径/门数/时间预算/模式/种子/版本/世界类型/平台，结果区出现“参数已修改；下方仍是上次搜索的结果。”，并且条件行始终显示**旧快照**（种子、版本、世界类型、中心、半径、门数、模式）。搜索运行期间字段锁定，不会误报。
- **状态覆盖**：running / complete / cancelled / budget / failed / idle；取消或预算到期但已有方案时保留方案并显示状态；取消/到期且尚无方案时使用明确文案，不再误报“失败”或崩溃。
- **统一会话状态修复**：`syncSearchSession()` 结束多人搜索时原按 `resultCount()==0` 判空（多人结果为 0），会把有方案的多人完成误报为 `empty`；现在把 `m_multiPlans` 非空视为有输出。
- **启动语言修复**：`MainWindow` 启动时只识别 `en` / `zh-TW`，而设置页持久化 `en-US` / `zh-TW`；重启后 QML 英文而 C++ `ui.*` 仍是中文。已按设置页同口径归一化（`en-US`/`en`/`english`、`zh-TW`/`tw`/`zh-hant`）。
- **运行状态/操作栏修复**：`QmlUiBridge::start()` 原先用 `m_window->m_running` 初始化 `m_running`，多人/环形搜索不设 legacy `m_running`，导致启动后运行态基线错误：
  - 结束时不发 `runningChanged`，硬件面板与操作栏永久停在“CPU 计算中/搜索中”；
  - `canStartChanged` 的 `m_last` 缓存与 `start()` 的直接 emit 不同步，结束操作栏显示“缺少必要信息”。
  - 现在 `start()`/`startCacheBuild()` 使用统一 `running()` 作为基线，`canStart` 走 `emitIfChangedBool`；结束后正常回到“CPU 模式 / 开始搜索”。
- 结果卡高度：单人 226；多人 `min(430, max(300, page.height*0.44))`；1000×650 与 1280×860 下均可滚动。

## 2. 关键文件

- `src/ui_qml/components/MultiFarmResultView.qml`（新）
- `src/ui_qml/components/MultiFarmPlanCard.qml`（新）
- `src/ui_qml/components/AppCard.qml`（自动高度；header hint 省略/右对齐）
- `src/ui_qml/pages/SearchPage.qml`（多人设置重构、隐藏通用范围、左列滚动、结果区接入）
- `src/ui_qml/main.cpp`（本地 QA 截图/滚动/结果预览钩子）
- `src/ui_qml/QmlUiBridge.h/.cpp`（结构化模型、meta/快照、copy/focus、运行态修复、多语言启动修复）
- `src/gui/mainwindow/MainWindow.h`、`MainWindowMultiFarm.inc`、`MainWindowRingMap.inc`、`MainWindow.cpp`（快照/状态、地图联动、无方案语义、启动语言）
- `cmake/QmlUi.cmake`（新 QML 文件）
- `scripts/qa/qml_state_matrix.ps1`（新增多人取消/完成场景与 `QML_MULTI` trace）
- `assets/i18n/{zh-CN,en-US,zh-TW}.json`、`qml-en-US.json`、`qml-zh-TW.json`（新增文案；清理 BETA 旧 key）
- `docs/research/multi_farm_formalization/`（本目录截图）

## 3. 验证

```text
QML state matrix（含 multi_cancel / multi_complete）  ALL PASS
check_ui_text.py                                      PASS（1401 keys × 3 languages，1254 referenced）
slime_tests --unit                                    PASS
reference 对拍                                        91/91 PASS
verify_projection_geometry.py                         PASS
verify_projection_versions.py                         PASS
verify_projection_standard_all_versions.py            PASS
audit_corruption.py                                   CLEAN
```

专项人工/截图验证（本地 QA）：

- 多传送门：完成、取消（有方案）、完整报告、方案 #2 选中 + 地图联动、过期提醒、英文设置/结果、1000×650 最小窗口、1280×860 默认窗口；
- 剪贴板：复制全部（1087 字节，原文开头“多人农场结果”）；复制假人 tp = `/tp @s 280 -38 120`；
- 字段写回：修改 `搜索半径` 16→17 生效（帮助文本同步），结果卡保持旧快照并出现过期提醒；
- 单人/缓存/设置页面在 `AppCard` 自动高度改动后截图回归正常。

## 4. 本次明确不做

- 不改 `MultiFarmPlanner` / `FastPlanner` / `Stream` 的算法、评分、GPU 注入与预算逻辑。
- 不新增多人“最多方案数”控件（核心并列最优最多 20 个，全部展示；单人 `targetCount` 不再出现在多人 UI）。
- 第一轮不做多人“附近/局部/全局/世界”预设。
- 不做结果区拖拽改变高度；当前按窗口高度自适应并内部滚动。
- 不 bump 版本、不发布 Release；仅刷新本地 `dist\SlimeFinderQML` 测试包。
