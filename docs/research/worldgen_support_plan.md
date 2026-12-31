# Java 专属世界生成支持：方案决策与落地记录

状态：**已实现并随 v3.18.4.0 Pre-release 测试版发布**（2026-12-25）。最初决策记录于 2026-12-24（随 v3.18.3.0 发布文档），实现于后续本地改动。**2026-12-31 追加**：Java 26.4 已加入版本表（26.4/26.4.1 合并为 `26.4`），`ice_caves` 仅在 26.4+ 的 Single Biome 列表提供；见 [java_26_4_update_2026-12-31.md](../java_26_4_update_2026-12-31.md)。

## 三个类型

| 叫法 | Java 类型 | 处理 |
|---|---|---|
| 群系巨大化 | Large Biomes | 与默认不同的群系布局（cubiomes `LARGE_BIOMES`） |
| 单一群系 | Single Biome（1.13–1.15 旧称 Buffet / Surface） | 全 Overworld 固定为一个所选群系 |
| 巨大化 | Amplified | **与默认归为同一类**：群系布局、权重、slime、投影均与默认相同 |

## 已确认决策

1. **巨大化与默认放同一类**：不做单独的 Amplified 选项，也不实现 Amplified 地形高度模型。UI 世界类型仅三选一：
   - `默认 / 巨大化`
   - `群系巨大化`
   - `单一群系`

   内部枚举可记为 `DefaultOrAmplified / LargeBiomes / SingleBiome`；元数据 `worldgen=default_or_amplified|large_biomes|single_biome`。对当前“基岩层平台 + 几何 H”的选址/投影口径，二者完全等价。
2. **单一群系允许任意 Overworld 群系**（包括权重为 0 的群系）；不静默排除。
   - 选中权重 0 群系时允许搜索，但界面/结果必须醒目提示“史莱姆权重 0 / 无有效刷怪面积”。
   - **必须先选择 Java 版本，才能选择具体群系**；未选版本或版本变化时禁用/重算群系列表。
3. **单一群系只做 Overworld 的 Surface 变体**；不支持 Nether/End/Cave/Floating Islands 单群系。
4. 世界类型是**全局设置**，同时作用于：搜索加权、群系地图、AFK 参考点、多传送门农场、投影界面显示。
5. 投影几何/文件名不变；允许在 `Metadata.Description` 记录 `worldgen=...`，单群系再加 `singleBiome=<name/id>`。文件名仍只含 placement 坐标。
6. 版本有效性：
   - 群系巨大化、巨大化：所有 21 个受支持 Java 版本（1.12.2–26.3）均可用；
   - 单一群系：1.13+（1.13.2 起可用；1.12.2 禁用）；
   - 三者互斥，不能组合；仅 Java；Bedrock 模式禁用世界类型控件并固定默认。

## 已知影响面（实施时）

- **slime chunk 不受任何世界类型影响**：三种模式只改变群系图与群系加权评分；投影方块/usable/猪人诱杀完全不变。
- 核心：`BiomeMap::init` 增加 WorldGenOptions；Large Biomes 向两次 `setupGenerator` 都传 `LARGE_BIOMES`；Single Biome 在 `biomeAt/biomeAtY/genArea/genAreaAtY` 入口做固定群系覆盖；`DefaultOrAmplified` 用 flags=0。
- 需要统一传参的调用点：Ring 搜索（m_ringBiome/seedBiome/farmBiome）、Multi-farm、AfkPlanner 严格重算、HeightRefiner、AFK 对话框、地图面板、BiomeWeightGrid（经 BiomeMap 自动继承）。
- 缓存：`PrescanSeedCache.javaPrescanSeedCacheKey`、Ring 状态、multi-farm/加权缓存必须加入 worldgen key；切换世界类型要失效旧加权结果；纯 slime 布局缓存可保持独立。
- UI：搜索设置新增世界类型三选一；选“单一群系”再显示可搜索的固定群系选择器（要求先有有效 Java 版本），显示权重；地图/结果/AFK/多农场/投影同步显示；配置新增 `worldGen`、`singleBiome`；1.12.2 隐藏单一群系，Bedrock 禁用。
- 需补测试：Large Biomes 与默认的群系差异/并行一致性；Single Biome 全查询固定/1.12.2 拒绝/权重0警告；Amplified 与默认逐项相等；缓存隔离；QML 状态矩阵；投影仅多 metadata 行、几何与全部版本总量不变。
- 方案完整背景见本轮对话记录及 `docs/research/projection_final_standard.md`。

## 实现落地（2026-12-25）

### 核心

- `src/core/BiomeMap.h/.cpp` 新增 `WorldGenType { DefaultOrAmplified, LargeBiomes, SingleBiome }`、`WorldGenOptions { type, singleBiomeId }`、`worldGenTypeId/fromId`、`worldGenKey`、版本支持判定与 `singleBiomeChoicesForVersion`。
- `BiomeMap::init(versionId, seed, WorldGenOptions = {})`：
  - `LargeBiomes`：`setupGenerator(..., LARGE_BIOMES)`；`genAreaAtY` 的并行局部 `Generator` 也带同一 flag（旧图层栈 + 1.18+ noise 均验证）；
  - `SingleBiome`：`biomeAt`/`biomeAtY`/`genArea`/`genAreaAtY` 直接返回固定群系（不建 cubiomes 生成器）；1.13+ 才允许；
  - `DefaultOrAmplified`：flags=0，与默认相同；不实现地形高度模型。
- 单群系候选表：按版本提供主要 Overworld 群系（经典 0–39、1.13 海洋变体、1.14 竹林、1.18 洞穴/山地、1.19 深暗/红树林、1.20 樱花、1.21.4 苍白花园、26.2 硫磺洞穴/斑驳森林等），1.13.2 起可选；1.12.2 空列表。
- 传播到所有群系使用者：
  - `AfkPlanOptions.worldGen` + `measureStrictForCandidates` 内部 `BiomeMap`；
  - `HeightRefiner(..., worldGen)` 的全部 4 处 Ring 调用与 2 处 AFK 对话框调用；
  - Ring：`m_ringBiome` 缓存带 worldGen、WGridCache worldGen 字段、seedBiome/farmBiome、prescan 缓存 key；
  - Multi-farm：worker 内 `BiomeMap::init(..., multiWorldGen)`；
  - Map：`MapPreviewWidget::setBiomeSource(version, seed, worldGen)` + 缓存 key；
  - AFK 对话框 `Context.worldGen`。

### 缓存

- `PrescanParams.worldGenKey`：默认世界留空（历史 key 逐字节不变，旧缓存继续可用）；群系巨大化/单群系带 `|worldgen=large_biomes` / `|worldgen=single_biome:<id>`。
- `javaPrescanSeedCacheKey` 追加 worldgen key；Ring `m_ringBiome`、`WGridCache` 使用 worldGen 比较；切换世界类型调用 `invalidateWorldGenDependentState()`：清 Ring 群系缓存、清旧结果、刷新地图、保存配置。
- 默认/巨大化与旧默认缓存兼容；大群系/单群系不会复用默认加权结果。

### UI / 配置 / 投影

- 搜索设置新增“世界类型”三选一：`默认 / 巨大化`、`群系巨大化`、`单一群系`；基岩版禁用并固定默认；1.12.2 的列表只剩 `默认 / 巨大化` 与 `群系巨大化`。
- 选择“单一群系”才显示“固定群系”下拉（版本过滤，中英双语标签）；显示“史莱姆刷怪权重”；权重 0 时橙色警告“该群系不刷史莱姆，可刷怪面积为 0”（地图标题同时标注“不刷史莱姆”）。
- 地图标题追加 `· 默认 / 巨大化 | 群系巨大化 | 单一群系 · <biome>`；单一群系地图为纯色。
- `config.json` 新增 `settings.worldGen`（0/1/2）与 `settings.singleBiome`；旧配置默认 0/1；加载时按当前版本校验并回退。已实测配置持久化（26.3 + single swamp 重启恢复）。
- 投影几何/文件名完全不变；`Metadata.Description` 新增 `worldgen=default_or_amplified|large_biomes|single_biome`，单群系再加 `singleBiome=<name>`。实测同 seed/placement 的大群系与单群系导出总块数一致（61983），仅 metadata 不同。

### 验证

- 新单测组 `[49] Java 世界生成类型`：
  - Large Biomes 在 26.3 / 1.16.5 / 1.12.2 均改变群系图；并行 `genAreaAtY` 与逐点 `biomeAtY` 一致；
  - Single Biome 所有查询固定；1.12.2 拒绝；1.13.2 拒绝 1.18+ 群系；26.3 不提供 26.4 ice_caves；
  - Default/Amplified 同类；prescan 缓存 key 隔离；
  - HeightRefiner：单群系蘑菇岛有效面积=0；森林权重 1.0 > 平原 ~0.9904；覆盖块数一致。
- 全量 `slime_tests --unit`、投影几何/版本/63 版本标准审计仍通过。
- QML 实测：26.3 下 Large Biomes 地图与默认不同并重新搜索；Single Biome plains 搜索正常；`mushroom_fields` 显示权重 0 警告且搜索无结果；从单群系切到 1.12.2 自动回退“默认 / 巨大化”，单群系选项隐藏；地图标题/投影结果条显示世界类型。
- 已知限制：单群系列表为精选的**主要** Overworld 群系（未穷举所有旧版变体）；只支持 Overworld Surface；不实现 Amplified 地形高度；未单独进游戏验证所有版本（群系算法由 cubiomes 单测与版本审计覆盖）。

![Large Biomes UI](worldgen_ui_large.png)

![Single Biome mushroom_fields 权重 0 警告](worldgen_ui_single.png)

## 历史：v3.18.3.0 发布说明

v3.18.3.0 只包含：投影标准定稿、猪人诱杀、基岩填充、投影导出 UI 重做、基岩版棋盘多层式等内容；**世界生成类型实现未进入该发布版**，在后续本地改动中实现。
