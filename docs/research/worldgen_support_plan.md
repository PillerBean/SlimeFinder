# Java 专属世界生成支持：方案决策记录（待实施）

状态：**方案已定，尚未动工**（2026-12-24）。本轮只记录决策、随 v3.18.3.0 测试版发布文档；世界生成功能代码未进入本版。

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

## 本轮发布说明

v3.18.3.0 只包含：投影标准定稿、猪人诱杀、基岩填充、投影导出 UI 重做、基岩版棋盘多层式等内容；**不包含世界生成类型实现**。
