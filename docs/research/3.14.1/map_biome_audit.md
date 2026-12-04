# 高版本地图群系显示审计（Minecraft 26.3 / 26.2 等）

日期：2026-12-04，针对刚发布的 v3.14.1 测试版做补充检查。
结论：**原始 v3.14.1 构建存在少量变异群系显示问题，已在源码修复；发布版需要重新打包才会包含修复。**

## 检查方法

1. 用 vendored xpple/cubiomes 在 Java 26.3 下枚举所有 valid overworld biome id：
   - 共 **56 个** overworld ID：0–7、10–12、14、16、21、23–27、29、30、32、34–38、44–46、48–50、129、131、132、140、155、160、163、165、168、174、175、177–188。
2. 在 1.12.2 / 1.16.5 / 1.18.2 / 1.21.4 / 26.3 等多个版本、多个种子、2048²~4096² 范围实际调用 `genBiomes`，收集生成 ID。
3. 对比 `src/core/BiomePalette.inc` 与 cubiomes 的 base+128 变异 ID 规则。
4. 在单元测试中加入 2048×2048 大范围实际地图扫描：任何 `BiomeMap::nameFor(id)=="unknown"` 即失败。

## 发现的问题

cubiomes 的变异群系使用 `base + 128` 规则，但旧调色板按另一套历史 ID 编写：

| ID | 实际 26.x 群系 | 旧调色板结果 |
|---:|---|---|
| 140 | ice_spikes | 被标成 dark_forest_hills（名称/颜色错误） |
| 155 | old_growth_birch_forest | 被标成 bamboo_jungle_edge |
| 160 | old_growth_spruce_taiga | **缺失 → 未知群系** |
| 163 | windswept_savanna | **缺失 → 未知群系** |
| 165 | eroded_badlands | **缺失 → 未知群系** |
| 157/158/161/162/164/166/167 | dark_forest_hills / snowy_taiga_mountains / giant_spruce_taiga_hills / windswept_gravelly_hills / shattered_savanna_plateau / modified_wooded_badlands_plateau / modified_badlands_plateau | 部分错误/缺失（旧版本同样用到） |

因此**会**出现“未知群系 (id)”或名称/颜色不匹配，尤其是 1.12+ 的旧群系和 26.x 地图。

## 修复

- `BiomeMap.cpp` 新增 `kBiomeOverrides`，在旧调色板之前解析上述变异 ID；
- 颜色沿用语义对应色（如 140 冰雪白、160 云杉深绿、165 恶地橙）；
- 单元测试覆盖：
  - 140/160/163/165 的名称与颜色；
  - 26.3 下 2048×2048 大范围实际生成，`unknownIds == 0`；
  - 已有 26.2/26.3 新群系 187/188/189 调色板检查。
- 187/188 的 xpple `biome2str()` 返回 NULL，但应用地图使用自己的调色板名称，不受影响。

## 验证结果

- `slime_tests --unit`：全部通过（包含大范围 unknown=0 断言）；
- 26.3 的 56 个有效 overworld ID 与调色板+override 交集完整；
- 实际扫描 1.12.2/1.16.5/1.18.2/1.21.4/26.3 生成的 75 个不同 ID 全部可命名/上色；
- 实际地图会显示的正确名称包括 `ice_spikes`、`old_growth_spruce_taiga`、`windswept_savanna`、`eroded_badlands` 等。

## 发布状态

- **已发布的 v3.14.1 测试版包含旧调色板，仍有上述问题**；
- 修复已提交到 `flow-314-1`，但尚未重新打包/发布；
- 建议作为 **v3.14.2 测试版**重新打包发布（或经确认后替换测试资产），不要在未重新构建的 3.14.1 上声称已修复。
