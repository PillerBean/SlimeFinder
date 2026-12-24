# 投影导出种子/版本修复与版本严格性审计（v3.18.2.0 后本地修复）

## 问题

用户反馈：**只能导出种子 0 的投影**，不随种子输入框改变；并要求核对导出文件是否严格对应所选 Java 版本。

## 根因

1. **种子永远为 0**（环形/农场规划结果）：
   - QML 的环形搜索完成路径 `finishRingSearch()` 与中间结果 `showRingInterimResults()` 构造 `RunInfo` 时只填了 version/startX/startZ/region，**没有填 `info.options`**；
   - `m_lastInfo.options.worldSeed` 因此保持默认 0；
   - 投影的 `projectionInfo` / `projectionDefaultPath` / `exportFarmProjection` 全部读取 `m_lastInfo.options.worldSeed`，于是环形/规划农场结果永远按种子 0 生成投影；
   - 图案搜索路径本来有 `info.options = opt`，所以此前未暴露。
2. **版本可能使用旧行快照**：
   - 桥接层原本优先使用结果行缓存 `row.javaVersion`；虽然 MainWindow 切换版本会清空旧结果（必须重新搜索），但桥接层应直接以当前所选版本为准，避免任何陈旧快照。

## 修复

- `src/gui/mainwindow/MainWindowRingMap.inc`：
  - `finishRingSearch()` / `showRingInterimResults()` 补齐 `info.options.worldSeed`、`version`、`startX/startZ`（来源 `result->seed` / `m_ringUiState->seed`）。
- `src/ui_qml/QmlUiBridge.cpp/.h`：
  - 新增 `projectionSeedForIndex(index)`：优先读取结果行 `seed`，回退 `m_lastInfo.options.worldSeed`；
  - `projectionInfo` / `projectionDefaultPath` / `exportFarmProjection` 统一使用该 seed；
  - 三个投影入口统一使用**当前所选 Java 版本** `javaVersion()`（不再从旧行快照读版本）；`setJavaVersion()` / `setPlatform()` 触发结果行刷新；MainWindow 原本就会在切版本时清空旧结果，需重新搜索后导出；
  - 结果行新增 `seed` 字段。
- `src/core/FarmProjection.cpp`：
  - 描述字段从 `annulus=24-128` 修正为 `shell=24-128(3d)`（与三维球壳实现一致）。
- 新增严格审计脚本：`scripts/qa/verify_projection_versions.py`。

## 版本严格性审计

脚本对 **21 个支持版本** 都执行真实导出并解析 gzip NBT，检查：

- 根 `MinecraftDataVersion` 与版本表一致（如 26.3=5023、26.2=4903、1.21.11=4671、1.19.4=3337、1.18.2=2975、1.17.1=2730、1.13.2=1631、1.12.2=1343）；
- 根 `Version` / `SubVersion`：v7.1（1.20.6+）、v6.1（1.19.2/1.19.4）、v6（1.18.2）、v5（1.13.2–1.17.1）、v4（1.12.2）；不应有 SubVersion 时不写；
- 底层 Y：1.18+ = -64，1.17.1 及更早 = 0；`Metadata.Description` 的 `localY0` / `dataVersion` / `format` / 版本前缀一致；
- 调色板：
  - 现代版本：`minecraft:white_stained_glass`、`minecraft:obsidian`、`minecraft:magma_block`、`minecraft:nether_portal`（`Properties.axis` = 所选朝向）、`minecraft:white_carpet`；
  - 1.12.2：`minecraft:stained_glass[color=white]`、`minecraft:obsidian`、`minecraft:magma`、`minecraft:portal`（**无** axis 属性）、`minecraft:carpet[color=white]`；
- 解码全部 `BlockStates`：总方块数、传送门数对齐描述与元数据；填充存在；
- 尺寸/放置基准点：固定 265×6×265，seed52 → 放置 (-132, baseY, -132)；
- seed12345、AFK(0,0) 以外的坐标：描述、放置 (-268,-64,-156)、builtChunks=27 随种子变化；
- 现代/1.12.2 的 X 朝向 portal axis 属性各自正确。

结果：**24 项检查全部通过**（21 版本 + 2 个 X 朝向特例 + seed12345）。

## UI 回归测试

- 环形规划（seed=12345，初始 26.3）导出 → 文件 `DataVersion=5023`、`Version=7.1`、`seed=12345`；
- 切换版本为 26.2（按既有行为清空旧结果）→ 重新搜索 → 导出 → 文件 `DataVersion=4903`、`Version=7.1`、描述 `Java 26.2`，seed 仍为 12345；
- 图案搜索（seed=52）→ 26.3 / 26.2 两次导出同样分别得到 DataVersion 5023 / 4903、seed=52；
- 导出浮层显示 `Java 26.2 · 种子 12345`、挂机点与文件名一致（种子12345 / 版本26.2 / 放置6645,-64,-5404）。

说明：切换版本会按既有设计清空旧结果，必须重新搜索后再导出；新逻辑不沿用旧版本快照，也不会回退到种子 0。
