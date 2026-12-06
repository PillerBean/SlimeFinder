# 基岩版史莱姆刷怪机制版本史（研究）

日期：2026-12-06  
状态：**机制研究阶段，尚未改代码/尚未定版本号**  
适用对象：SlimeFinder 的 Bedrock 搜索、河流过滤、建议挂机高度、环形农场几何

## 0. 结论先行

### 0.1 史莱姆区块坐标本身没有发现版本性变化

目前可查资料中，Bedrock 的 **slime chunk 判定公式**始终是：

```text
seed = (uint32_t(chunkX) * 0x1F1F1F1F) ^ uint32_t(chunkZ)
MT19937(seed) 第一次输出 % 10 == 0
```

它只依赖区块坐标，不依赖世界种子，也不以游戏版本为输入。

- 该公式来自 @protolambda / @jocopa3 的逆向工程，2017 年的
  [slime-finder-pe](https://github.com/depressed-pho/slime-finder-pe) 已在使用；
- 当前 [Minecraft Wiki: Slime](https://minecraft.wiki/w/Slime) 仍描述同一算法；
- 未在 Wiki 历史、Mojira、版本 changelog 中找到“Bedrock slime chunk
  公式在 1.18/1.19/1.20 发生变化”的记录。

**因此不能把当前实现简单改成“按版本换公式”。真正变的是“区块内能不能刷、刷在
什么高度、什么群系、离玩家多远”。**

### 0.2 当前实现已经发现的版本性问题

| 问题 | 现状 | 研究结论 |
|---|---|---|
| Bedrock 建议挂机基准高度 | `afkBaseYForVersion()` 对 Bedrock 恒返回 `-63` | **1.18 之前世界最低层是 0，基准应为 1**；1.18+ 才是 -63 |
| 河流过滤 | `BedrockRiverFilter` 同时删除 `river` 和 `frozen_river` | `river` 无 `monster` tag，确认不刷史莱姆；`frozen_river` 有 `frozen` tag，Wiki 明确写史莱姆可在其区块生成。**当前很可能误删冻河** |
| 河流过滤的 Y | 固定用 `y=63` 查询群系 | 1.18+ 是三维群系；应查询“候选刷怪层/挂机层”的群系，而不是地表 Y=63 |
| 旧版世界高度 | Bedrock 搜索的结果展示/基准 Y 没有按版本分档 | 1.18 前后必须分档；旧存档升级后还会出现新旧区块混合 |
| 环形农场外半径 | 默认按 128 格处理 | Bedrock 旧版/不同模拟距离的刷怪半径不同，不能用 Java 的 128 直接倒推 |
| 旧版刷怪 bug 窗口 | 未提示 | 1.11.1~1.11.2、1.12.0~1.16.0 有“史莱姆区块不刷”级别的问题；1.16.100 才修复 |

## 1. 当前版本（26.52 基线）机制

B 站视频 [《为什么基岩版的刷怪机制那么抽象？》BV1sMxH6qEAV](https://www.bilibili.com/video/BV1sMxH6qEAV)
讲的是 **26.52 当前机制**，不是历史版本：

- 刷怪分“地表”与“洞穴”两类，分别有独立名额；
- 每个区块每 tick 有 `11/2000` 概率尝试刷怪；
- 先在随机 X/Z 从上往下找可生成方块，第一次算地表，之后算洞穴；
- 有全局怪物上限、分类上限、密度上限；
- 史莱姆区块在地下 `Y < 40`，忽略亮度；
- 沼泽地表 `Y=51~69`，亮度 ≤7，受月相影响。

视频参考的 1.16.40 文章 [《【MCBE】生成机制讲解（1.16.40）》cv12809481](https://www.bilibili.com/read/cv12809481)
还明确写了 1.16.40 的生成半径是 **玩家周围 24~54 格球壳**。这说明：

```text
“当前 26.52 的模拟距离 4/6+ 刷怪范围”
≠ “1.16.40 的 24~54 格”
≠ “1.18.12 实测的 24~128 格”
```

这些不能互相倒推。

## 2. 版本边界时间线

以下按“对搜索/农场有影响”的时间点列出。置信度：
**A** = 官方 changelog / Wiki 明确；**B** = Mojira 已确认或社区重复实测；**C** = 仅有单点报告/推断，需 BDS 复测。

### 2.1 区块算法与高度

| 版本 | 变化 | 对 SlimeFinder 的影响 | 置信度 |
|---|---|---|---|
| Bedrock 早期 | slime chunk 逆向公式已存在 | 坐标列表全版本共用，不按版本换公式 | A/B |
| < 1.18.0 | 世界高度 0~255（旧世界） | 史莱姆区块可用 Y 为 **0~39**；推荐基准 Y=1 | A |
| 1.18.0（2021-11-30） | Caves & Cliffs Part II：世界高度 -64~319；三维群系；旧区块升级 | 史莱姆区块可用 Y 扩展到 **-64~39**；基准 Y=-63；旧存档会出现新旧区块混合 | A |
| 1.19.0 | 红树林沼泽加入 | 红树林沼泽是合法史莱姆生成群系；不影响区块公式 | A |
| 1.21.0 | 成群生成位置从方块西北角改为方块中心（MCPE-99315） | 不改变区块判定；只影响落点/农场收集坐标 | A |
| 26.50 / 26.52 | 26.50 changelog 未列史莱姆刷怪规则变化 | 当前 26.x 可沿用“Y<40 + 群系 tag”模型 | A |

### 2.2 刷怪规则 / bug 窗口

| 版本 | 变化/问题 | 对搜索的影响 | 置信度 |
|---|---|---|---|
| 1.11.1~1.11.2 | [MCPE-46274](https://bugs.mojang.com/browse/MCPE/issues/MCPE-46274)：史莱姆区块不刷史莱姆；1.11.3 恢复 | 旧版本结果不可靠 | B |
| 1.12.0~1.16.0 | [MCPE-49303](https://bugs.mojang.com/browse/MCPE/issues/MCPE-49303)：史莱姆区块/沼泽不刷或挖开后停刷；1.16.100 修复 | **1.12~1.16.0 不能按当前规则承诺** | B |
| 1.16.201 | Wiki：平坦世界地表不再刷史莱姆 | 超平坦世界需要单独规则；普通世界不适用 | A |
| 1.17.0~1.19.9 | [MCPE-119396](https://bugs.mojang.com/browse/MCPE/issues/MCPE-119396)：1.18 前创建的平坦世界不再刷史莱姆；1.19.10 修复 | 旧平坦世界需版本判断 | A |
| 1.19.10.20 Preview | 新 `slime.json` 修复 MCPE-153502，但引入多个错误：[MCPE-156411](https://bugs.mojang.com/browse/MCPE/issues/MCPE-156411) | Preview 限定，正式版前已修 | A |
| 1.19.10.23 | 修复 MCPE-156411；最终 1.19.10 含此修复 | 1.19.10 正式版恢复“区块/沼泽都可刷” | A |
| 1.19.81~1.20.14 | [MCPE-170073](https://bugs.mojang.com/browse/MCPE/issues/MCPE-170073) / [BDS-18310](https://bugs.mojang.com/browse/BDS/issues/BDS-18310)：沼泽只在实际亮度 0 刷；1.20.15 玩家复测恢复 1~7 | **沼泽地表规则有回归窗口**；无官方 changelog 条目，标 B/C | B/C |
| 1.20.50 | [MCPE-102197](https://bugs.mojang.com/browse/MCPE/issues/MCPE-102197) 修复：模拟距离 ≥6 时，距离 6 区块的怪也能刷 | 只影响环形农场外半径，不影响区块坐标 | A |

### 2.3 当前正式规则（1.20.50+ / 26.x）

```text
史莱姆区块（所有版本共有）：
  区块公式命中
  + 维度 = 主世界
  + 生成 Y < 40（1.18 前 0~39，1.18+ -64~39）
  + 空间足够（大型史莱姆 2.08^3，实际按 3x3x3 空间检查）
  + 忽略亮度、天气
  + 群系必须是以下 tag 之一：
      monster / swamp / mangrove_swamp / frozen
  + 排除 river（无 monster tag；MCPE-161245）

沼泽地表（与区块无关的另一条路径）：
  + swamp / mangrove_swamp
  + Y=51~69
  + 亮度 ≤7
  + 月相概率 + 50% 额外判定
  + 1.19.81~1.20.14 有“只有亮度 0 才刷”的回归（B/C）
```

## 3. 群系过滤：当前实现的具体错误

### 3.1 `river` vs `frozen_river`

Mojira [MCPE-161245](https://bugs.mojang.com/browse/MCPE/issues/MCPE-161245) 的核心结论：

- Bedrock 的 `river` 群系从来没有 `monster` tag；
- 1.18 后河流变大，玩家更容易遇到“河边农场不刷怪”；
- 如果史莱姆区块落在 `river` 群系，**任何 Y 都不刷史莱姆**；
- 该 issue 至今 Open/Confirmed。

但 [Frozen River](https://minecraft.wiki/w/Frozen_River) 页面明确写：

> In Bedrock Edition, ... as well as drowned underwater and slimes on slime chunks.

其 Bedrock spawn table 也列出 Slime（仅史莱姆区块）。原因是 Frozen River 带有
`frozen` tag，而当前 `slime.json` 的 `biome_filter` 包含：

> 注意：普通 River 的 Wiki Bedrock spawn table 也列了 Slime，但
> [MCPE-161245](https://bugs.mojang.com/browse/MCPE/issues/MCPE-161245)
> 是 Confirmed 的“river 区块任何 Y 都不刷”。Wiki 表格和实际引擎在这里有冲突，
> 所以河流过滤不能只按 Wiki 表格实现，必须以 BDS 实测为准；当前先把
> “river 不刷、frozen_river 可能可刷”作为待验证假设。


```json
{"test": "has_biome_tag", "operator": "==", "value": "frozen"}
```

**结论：当前 `BedrockRiverFilter` 同时过滤 `river` 和 `frozen_river`，很可能误删
冻河史莱姆区块。** 需要 BDS 复测，但这是目前证据最强的代码缺陷。

### 3.2 过滤 Y 坐标

当前 `BedrockRiverFilter.cpp`：

```cpp
input += ... " 63\n";   // 固定在 y=63 查询
```

1.18+ 是三维群系；`Y=63` 是地表群系，不是史莱姆区块实际生成层的群系。
例如地表为河流、地下为滴水石洞穴时，按 Y=63 查会把整个区块误删。

建议：

```text
候选刷怪层 Y 由版本 profile 决定：
  <1.18: 用 y=30 或候选平台层（0~39）
  1.18+: 用候选平台层（-64~39）
```

但 Mojira 又报告“river 区块任何 Y 都不刷”，说明 Bedrock 的群系过滤可能仍按
2D/区块级群系处理。**这是必须实测的分歧点。**

### 3.3 其他群系

当前 `slime.json` 的 `biome_filter`：

```text
monster / swamp / mangrove_swamp / frozen
```

因此以下群系不满足条件（理论）：

- `river`（无 monster tag）
- `mushroom_fields`（无 monster tag）
- `deep_dark`（无 monster tag；需逐版本确认）
- 其他无 monster/frozen/swamp tag 的群系

当前工具只过滤河流，未做完整群系过滤。版本化时建议把“群系 tag 是否满足”
作为独立步骤，而不是只维护 river 特例。

## 4. 旧版世界高度与建议挂机高度

当前代码：

```cpp
int afkBaseYForVersion(int javaVersionId, bool bedrock) {
    if (bedrock) return -63;          // 所有 Bedrock 版本
    ...
}
```

这是典型的“用最新机制倒推旧版”。正确模型：

| Bedrock 版本 | 世界最低层 | 史莱姆区块可刷 Y | 推荐基准 Y |
|---|---:|---:|---:|
| < 1.18.0 | 0 | 0~39 | **1** |
| >= 1.18.0 | -64 | -64~39 | **-63** |

注意：

- 1.18 前创建、1.18 后升级的旧世界：旧区块基岩层仍在 0，新区块才到 -64；
  这是“混合世界”，不能只按版本判断某一个区块的地下最低层。
- 当前结果展示中的 `spawnY` 还有一处硬编码：Bedrock 固定为 1；与
  `afkBaseYForVersion()` 的 -63 不一致，应统一到版本 profile。

## 5. 环形农场半径：也不能用 128 倒推

Bedrock 的刷怪距离由 **模拟距离** 和 **版本** 共同决定：

| 场景 | 刷怪范围 | 来源 |
|---|---|---|
| 1.16.40 旧机制 | 玩家周围约 24~54 格球壳 | B 站 1.16.40 文章（B/C） |
| 1.18+ 模拟距离 4 | 24~44 格 | Wiki: Simulation distance（A） |
| 1.18+ 模拟距离 ≥6（1.20.50 前） | 24~128 格，但存在 6 区块边界 bug | MCPE-102197（A） |
| 1.18+ 模拟距离 ≥6（1.20.50 后） | 24~128 格且 ≤n-1 区块曼哈顿距离 | Wiki + MCPE-102197（A） |
| 1.20.50 起 | 修复“模拟距离 6 时第 6 区块不刷” | MCPE-102197（A） |

所以 Bedrock 的环形农场外半径不能一律 128：

```text
< 1.18: 约 54（待实测）
>= 1.18 且模拟距离 4: 44
>= 1.18 且模拟距离 >=6: 128
```

当前工具使用“内 24 / 外 128”必须至少：

- 在 Bedrock 旧版提示风险；
- 或增加“模拟距离”选项；
- 或在结果中同时给出“可刷半径”与“推荐半径”。

## 6. 刷怪上限 / 名额：不是区块判定，但影响农场建议

Bedrock 当前（26.x）有：

- 全局怪物上限 200；
- 地表/洞穴分开的 population control 名额；
- 特定生物密度上限（density cap）；
- 史莱姆区块刷出的史莱姆算“洞穴”类别（按生成位置/方式）。

这些不改变“某个区块是不是史莱姆区块”，但会决定：

- 一个区块农场实际效率；
- 环形农场是否需要清洞穴/点亮；
- 多农场之间是否会抢名额。

当前 SlimeFinder 只做区块搜索与几何加权，没有建模这些上限；研究阶段先标注为
**农场效率因素，不进入区块判定**。

## 7. 版本化实现建议

### 7.1 不要改区块公式

保留：

```text
bedrock_is_slime(cx, cz) = MT19937((cx * 0x1F1F1F1F) ^ cz).first % 10 == 0
```

增加的是 **profile**：

```cpp
struct BedrockSpawnProfile {
    bool worldHasNegativeY;       // >=1.18
    int worldMinY;                // 0 / -64
    int slimeChunkYMaxExclusive;  // 40
    int swampYMin, swampYMax;     // 51 / 69
    bool riverAllowed;            // false
    bool frozenRiverAllowed;      // true（待实测）
    bool hasMangroveSwamp;        // >=1.19
    bool flatWorldGroundSlimes;   // 1.16.201 后 false；1.19.10 修旧图
    bool swampLightBug;           // 1.19.81~1.20.14（B/C）
    bool spawnCenterAtBlockCenter;// >=1.21
    int spawnRadiusMin;           // 24
    int spawnRadiusMax;           // 44 / 128 / 54
};
```

### 7.2 版本分桶（先按可验证边界）

```text
legacy_pre_1_11_3       (区块 bug 窗口)
legacy_1_11_3_to_1_16_0 (MCPE-49303 窗口)
v1_16_100_plus
v1_18_0_plus            (负 Y + 三维群系)
v1_19_0_plus            (红树林)
v1_19_10_plus           (新 slime spawn rules 修复)
v1_19_81_to_1_20_14     (沼泽亮度回归，B/C)
v1_20_15_plus
v1_20_50_plus           (模拟距离 6 区块边界修复)
v1_21_0_plus            (生成点方块中心)
v26_x
```

### 7.3 接入点

1. `HeightRefiner::afkBaseYForVersion()`：增加 Bedrock version 参数；
2. `BedrockRiverFilter`：
   - 只过滤 `river`，保留 `frozen_river`（待 BDS 确认）；
   - 查询 Y 改为候选刷怪层；
3. `MainWindowRingMap`：
   - Bedrock 环形农场外半径按版本/模拟距离；
   - 结果行显示对应版本的基准 Y；
4. 搜索页 Bedrock 版本下拉：
   - 现有版本选择已存在，但此前只用于河流过滤/多人农场群系；
   - 新版本应把它作为 Bedrock 刷怪 profile 的唯一来源。

## 8. 尚需实测的开放问题

按优先级：

1. **frozen_river 是否真的能刷史莱姆区块**（当前工具误删？）
2. **river 区块在 1.18+ 地下三维群系中是否真的“任何 Y 都不刷”**（影响过滤 Y）
3. **1.19.10 正式版是否完全修复 Y=40/41、沼泽 Y=70/71 的 off-by-one**
4. **1.19.81~1.20.14 沼泽亮度回归的准确修复版本**（1.20.15 只是玩家复测）
5. **1.18 前 Bedrock 刷怪半径是固定 54 还是随模拟距离变化**
6. **旧世界升级后混合区块的最低层与史莱姆可刷 Y**
7. 1.16.100 前各版本的实际 slime 刷怪是否可用（bug 窗口）

这些不应靠“最新版推导”，应在 BDS/旧客户端上做矩阵实测，或至少用旧版行为包 +
官方 bug 修复版本作为证据。

## 9. 建议的下一步

1. 先按本文建立 **BedrockMechanicsProfile** 纯函数与单元测试（不改区块公式）；
2. 修正已确认的两个硬错误：
   - Bedrock <1.18 的 `baseY=1`；
   - `frozen_river` 不再无条件过滤（先做成可配置/待实测）；
3. 用 BDS/旧版客户端补 8 个开放问题的实测；
4. 再决定版本号：
   - 完整版本化 Bedrock 刷怪规则 = 新大功能，建议 `3.16.0.0`；
   - 只修河流/高度/显示 = 修复，`3.15.6.2` 或 `3.15.7.0` 视范围。

## 10. 追加复核：层高概率与三维群系（2026-12-06）

### 10.1 Bedrock 没有“Y 越低，刷怪概率越高”

这一点已核实为 **真**：

- 中文 Minecraft Wiki「生物生成」的 **Bedrock 版**明确写的是：
  在区块内随机 X/Z 后，**从世界最高处向下遍历**；第一个通过空气检测的方块算地表生成，
  之后继续向下遍历，对其他合适方块尝试洞穴生成，直到世界底部；
- 这是“逐个可生成表面尝试”，没有 Java 版那种“生成点高度在 `[minY, 最高方块]`
  区间随机，最高方块越低、每一层被选中的概率越大”的深度权重；
- Bedrock 的 `slime.json` 也没有按 Y 加概率的字段，仅有 `Y<40` 这类高度过滤
  （实际主要是引擎硬编码）。

结论：

```text
Bedrock 低 Y 不会获得额外刷怪概率。
低 Y 只可能因为洞穴/可生成表面更多而间接增加尝试机会；
对于固定的一层农场，没有“越深越好”。
```

因此当前 Bedrock 环形搜索把基准 Y 取为 -63，并在 H=0 时建议
平台层 Y=-63，是**由旧模型继承来的错误建议**。

实测证据（当前构建，Bedrock 环形探针）：

```text
[PROBE] RESULT rank=1 ... hasHeight=1 H=0 ...
[环形] 建议挂机高度：... 基准Y=-63 ...
```

H=0 时建议绝对 Y=-63，属于世界最底层附近；这既没有概率收益，也会增加
挖空/洞穴怪/基岩附近施工成本。

### 10.2 Bedrock 建议高度不能固化：地表/洞穴是两套名额

上一版曾提出“固定在 Y=39”，这个结论**不成立**。Bedrock 的自然生成按
“生成位置”把生物分成 **地表（surface）** 与 **洞穴（cave）** 两类，
两套 population control 上限互不占用（当前主世界怪物：地表 8、洞穴 16，
实际数值按版本 profile 取值）。因此“固定在某一层”只能优化其中一条路径，
不能保证最大效率。

关键机制：

- 对每个候选区块，随机 X/Z 后从世界顶部向下扫描；
- **第一个**通过空气检测的方块 → 地表生成尝试 → 计入地表上限；
- 继续向下找到的合适方块 → 洞穴生成尝试 → 计入洞穴上限；
- 结构生成、转化生物通常计入洞穴；刷怪笼生成计入地表；
- 洞穴上限更大（当前 8 vs 16），但洞穴生成要和周围所有洞穴表面共享；
  地表上限更小，但每个区块只有第一次地表尝试，且更容易用 roof/光照/铺半砖
  控制竞争表面。

所以高度优化至少要同时考虑：

| 因素 | 地表农场 | 洞穴农场 |
|---|---|---|
| 名额 | 较小（当前 8） | 较大（当前 16） |
| 生成尝试 | 每区块一次“第一表面” | 向下继续扫描，多个洞穴表面 |
| 竞争 | 其他地表怪 | 周围所有洞穴可生成表面 |
| 可控性 | 屋顶/铺面/光照容易清场 | 需要清空/点亮大范围洞穴 |
| 选址高度 | 通常靠近刷怪带上沿/地表 | 可利用深层，但越深自然洞穴面越多 |
| 版本 | 地表/洞穴分类规则随版本变化 | 同上 |

因此正确的模型不是“选最低 Y”也不是“固定 Y=39”，而是：

```text
candidate Y
  → 判定该层是 surface 还是 cave（需要地表/屋顶/地形信息或用户声明）
  → 取对应版本的 surface/cave cap
  → 估计该层在 24~128 格刷怪范围内的竞争可生成表面
  → 结合环形区块几何覆盖、模拟距离、建造/清场成本评分
  → 选择“地表方案 / 洞穴方案 / 自动方案”
```

**没有世界地形/洞穴数据时，不能可靠地自动给出唯一最优 Y。**
可行做法：

1. 默认给“地表方案”和“洞穴方案”两个候选及各自理由；
2. 让用户选择农场类型（地表/地下/已有矿洞/是否做屋顶）；
3. 如未来读取 Bedrock 存档/高度图，再做逐区块地表/洞穴判定；
4. 不再把 H=0、baseY=-63 或固定 39 当成普适答案。

> 当前环形探针在 Bedrock 下得到 `H=0`、建议 Y=-63，这既没有层数概率收益，
> 也没有考虑地表/洞穴名额，属于必须替换的旧模型。

### 10.3 三维群系：Java 同样存在，当前实现确实没有按农场高度采样

Java 1.18+ 也是三维群系（地下洞穴群系与地表不同）。当前代码审计：

| 位置 | 当前采样 | 是否农场高度 |
|---|---|---|
| `HeightRefiner::refine()` (`src/core/HeightRefiner.cpp`) | `m_biome.biomeAt(wx, wz)` → 默认地表 Y≈63 | **否** |
| `BiomeWeightGrid::weightAt()` (`src/core/BiomeMap.cpp`) | `m_map->biomeAt(...)` → 地表 | **否** |
| `AfkDialog::weightAtBlock()` | `m_biome.biomeAt(...)` → 地表 | **否** |
| Java 多人农场 `MainWindowMultiFarm.inc` | `biomeAtY(bx, weightY=39, bz, 1)` | **否**：农场目标层是 Y0=-63，采样却在 Y=39 |
| Bedrock 河流过滤 `BedrockRiverFilter.cpp` | 固定 `y=63` | **否**：应使用候选刷怪/农场层 |

其中 Java 多人农场最需要复核：代码注释明确“窗口得分 raw 口径不变，
群系权重仍在旧刷怪层 Y=39 采样”，但 1.18+ 的 Y=39 与 Y=-63 可能属于
不同三维群系（例如地下洞穴/深暗之域），会直接影响权重和排序。

### 10.4 修正原则

1. Bedrock 高度改为“地表/洞穴双方案 + 版本 cap + 竞争表面”模型，不能固定为 39 或 -63；
2. 所有群系权重/河流过滤使用 **实际农场层 Y**：
   - Java 多人农场：目标平台层 Y0（当前 -63）；
   - Java 单人环形：最终平台层 `baseY + bestHeight`（需要两遍计算，或固定为约定的农场层）；
   - Bedrock：版本 profile 决定的刷怪/平台层（建议平台顶/生成 39，方块地板 38）；
3. `biomeAtY(..., y, ..., 1)` 的 Y 必须与 `spawnWeight` 的使用层一致；
4. 修改后需重跑 Java/ Bedrock 环形探针、参考对拍、GUI 自检，确认排序/阈值变化
   是有意为之，而不是破坏旧口径。

### 10.5 多层农场：建议高度改为“Y 区间 + 平均效率”

用户确定的结构口径：

```text
农场 = 充分利用 Y<40 的区域
从世界可建最低层一直向上堆叠刷怪层
每层之间留出史莱姆生成空间
不再为候选点选一个固定“最佳 Y”
```

#### 10.5.1 层间距

史莱姆生成碰撞箱约 2.08×2.08×2.08。为容纳大史莱姆：

```text
每层至少需要 3 格空气（实际按 ≥2.08 计算）
工程上按 4 格“层间距/层高”排布最稳妥：
  第 n 层地板方块：Y = y0 + 4n
  其上生成位置：Y = y0 + 4n + 1
  下一层地板：Y = y0 + 4n + 4
```

如果只用 3 格层高，部分尺寸的史莱姆可能因空间不足被拒绝；不能把 3 格当默认。

层数：

```text
1.18+：Y=-64..38 放地板 → 约 26 层（4 格 pitch）
1.18 前：Y=0..38 放地板 → 约 10 层
```

#### 10.5.2 三维群系折算

不能只按地表群系给整个候选点一个权重。应逐层：

```text
layerWeight(y) = Σ 该层有效刷怪面积内的 slime 允许/权重
```

1.18+ 用 `biomeAtY(..., y, ..., 1)` 查询；1.18 前群系是二维的，
同一 (x,z) 各层权重相同。

#### 10.5.3 地表/洞穴 cap 折算

逐层判断该层是否是该 X/Z 的“第一个空气检测表面”：

```text
surface 层 → 地表 cap（当前 8）
cave 层   → 洞穴 cap（当前 16）
```

实际农场通常：

- 顶部露天层：surface；
- 顶部有实体屋顶后的所有层：cave；
- 若整个农场在自然地表以下：全部 cave。

不能给所有层都乘同一个 cap。

#### 10.5.4 平均效率排序

用户要求按“统计学的平均效率”排序，而不是“取某一层最大覆盖”。
建议候选点评分：

```text
E(candidate) =
    (1 / N_layers)
    * Σ_{y in layers}
        A_y              // 该层在 24~128 刷怪球壳内的有效 slime 面积
      * B_y              // 该层三维群系允许性（0/1）
      * P_y              // 该层史莱姆在候选权重中的占比（硫黄洞穴 = 0.4）
      * S_y              // 层结构可生成性/间距因子
```

其中：

```text
A_y：既要扣掉玩家 24 格禁刷球，也要按 sqrt(128² - ΔY²) 收缩外半径
B_y：slime 在该层群系是否允许；Bedrock 权重多为 1/0
C_y：surface cap 与 cave cap 归一化后分别计入
S_y：层地板可生成、空间足够、无遮挡
```

候选点排序用 `E` 的平均值；同时输出：

```text
surface 层数 / cave 层数
surface 平均效率 / cave 平均效率
总有效层数
最高/最低有效 Y
```

这样：

- 不再出现 Bedrock `Y=-63` 的单一建议；
- 不再假定“越高越好”或“越低越好”；
- 能把“多层刷怪塔 + 三维群系 + 双 cap”统一到同一个评分里。

#### 10.5.5 仍必须显式处理的量

平均效率不是纯几何量，以下参数必须来自版本 profile 或用户输入：

1. 模拟距离/刷怪半径（24~44 或 24~128）；
2. surface/cave 上限及版本差异；
3. 农场是否有屋顶、是否清空周围洞穴；
4. 玩家 AFK Y（决定 24 格禁刷球和每层 128 球半径）；
5. 击杀/清除速度（决定 cap 占用与平均吞吐）；
6. 层间距（4 格推荐，3 格需实测）；
7. 旧世界混合区块（1.18 前区块最低层不同）。

因此正确的产品输出不是“一个 Y”，而是：

```text
候选点 + 多层农场方案 + 平均效率 + 地表/洞穴拆分 + 风险说明
```

### 10.6 简化模型：全层农场 + 平均效率

用户明确锁定以下简化假设：

```text
1. 农场区域只会生成史莱姆，且生成不受影响
2. 每层只留 3 格空气，极限利用
3. 史莱姆刷出后立即转移，不存在概率消失
4. 100% 收集率
5. 不考虑抢夺等附魔
```

在这些假设下，模型可以大幅收缩。

#### 10.6.1 层结构

```text
地板方块：Y = y0, y0+4, y0+8, ...
每层空气：floor+1, floor+2, floor+3（3 格）
生成位置：floor+1（Y<40）
```

3 格空气足够 2.08 格的史莱姆，层 pitch 固定为 4。

层数上限：

```text
1.18+：Y=-64..36 放 26 层地板（每层 3 格空气）
1.18 前：Y=0..36 放 10 层地板
```

> 上层地板不能放在 38，否则会侵占下一层的 3 格空气；
> 极端利用时按 4 格 pitch 从世界底部向上排满。

#### 10.6.2 在这些假设下可以忽略的量

| 机制 | 是否还需参与排序 | 原因 |
|---|---|---|
| surface/cave cap | **不需要** | 史莱姆刷出立即转移，数量永远达不到上限 |
| 其他怪物竞争 | 不需要 | 假设只生成史莱姆 |
| 3D 群系允许性 | **不能全部当 1** | 蘑菇岛/深暗/河流等仍可能不允许史莱姆；必须逐层排除 |
| 概率消失/清除 | 不需要 | 立即转移 |
| 收集率 | 不需要 | 100% |
| 抢夺/附魔 | 不需要 | 只影响掉落，不影响刷怪排序 |
| 生成空间检测 | 只需固定 3 格空气 | 题目固定 |
| 层间 cap 分配 | 不需要 | 无存量史莱姆 |

仍然必须考虑的只有：

1. **版本/世界高度 → 层数**
2. **每层的激活几何**：24 格禁刷球 + 128 格刷怪球
3. **玩家 AFK Y** 对每层激活面积的影响
4. **候选点的 slime chunk/环形几何**
5. **逐层三维群系允许性**
6. **26.20+ 硫方怪污染（硫黄洞穴层）**
7. **Bedrock 每区块每 tick 的生成尝试频率**

#### 10.6.3 平均效率公式

由于每层都提供均匀的生成表面，且只有史莱姆：

```text
E(candidate) =
    (1 / N_layers)
    * Σ_{y = y0}^{y_top, step 4}
        A(y)
```

其中：

```text
A(y) = 该层在玩家 24~128 格三维球壳内的有效史莱姆生成面积
```

不需要再乘 surface/cave 权重、生物权重、掉落权重。

若玩家 AFK Y 固定，则每层的外半径：

```text
R_out(y) = sqrt(128² - (y - Y_afk)²)
R_in(y)  = sqrt(max(0, 24² - (y - Y_afk)²))
```

层与玩家距离超过 128 时，A(y)=0；层位于 24 格内被禁刷，A(y)=0。

#### 10.6.4 排序退化后的含义

在这组假设下，“统计学平均效率”就是：

```text
所有层平均的可用刷怪面积
```

而不是：

```text
单层最优面积
surface/cave cap 利用率
掉落期望
```

因此候选点的排序会从“最佳挂机高度/单层几何”转为：

```text
候选点 → 26 层（或 10 层）的逐层有效面积 → 取平均 → 排序
```

这正符合“充分利用 Y<40 区域”的多层农场结构。

#### 10.6.5 不可刷群系与硫方怪

“农场区域只生成史莱姆”是一个**目标**，不是自动成立的事实。即使采集、
cap、死亡都简化，仍有两类因素不能忽略。

##### A. 不可刷史莱姆的群系

Bedrock 的 slime 生成仍要满足群系 tag。即使农场全建在 slime chunk：

```text
mushroom_fields / mushroom_field_shore → 不刷敌对生物 → 史莱姆 0
deep_dark                              → 不刷怪 → 史莱姆 0
river                                  → 无 monster tag → 史莱姆 0（MCPE-161245）
frozen_river                           → 待实测；Wiki 写可在 slime chunk 刷
```

所以简化公式里的 \(B_y\) 不能全部设为 1，而应改成：

```text
B_y = 该层 (x,z) 位置是否允许史莱姆（0/1）
A_y = slime chunk 且 B_y=1 的有效生成面积
```

三维群系按层查询：

- 1.18+：同一 (x,z) 在不同 Y 可能是 different 洞穴群系；
- 1.18 前：2D 群系，同列各层相同。

如果整层落在蘑菇岛/深暗/河流，该层贡献为 0，不能计入平均分母。

##### B. 硫方怪（Sulfur Cube）

Bedrock 26.20 是实验版本，26.30（2026-06-16，26.30 release）正式进入常规玩法。

**正式版口径需要区分两个“monster”**：

- 26.30 起，硫方怪的实体 `type_family` 已不再包含 `monster`：
  `["sulfur_cube", "animal", "mob"]`；
- 但同一个实体仍有 `spawn_category: monster`；
- `spawn_rules/sulfur_cube.json` 的 `population_control` 仍是 `monster`；
- 因此它仍然走怪物生成规则、占用 monster 类名额，只是行为上是被动生物、
  不再被部分以 `type_family=monster` 为条件的 AI 当作怪物；
- 26.30 正式版还修了“硫方怪不能在和平难度生成”（MCPE-237716），
  这正说明它的生成分类仍是 monster。

截至正式版 26.60，行为包数据仍是：

```text
spawn_category = monster
population_control = monster
type_family = sulfur_cube, animal, mob
```


#### 正式版逐版核对（只列已发布版本）

| 正式版 | sulfur cube 是否存在 | `type_family` 含 `monster` | `spawn_category` | `population_control` |
|---|---:|---:|---|---|
| 26.20.26 | 否（仍是实验内容） | N/A | N/A | N/A |
| 26.30.5 | 是 | **否** | monster | monster |
| 26.40.05 | 是 | **否** | monster | monster |
| 26.50.4 | 是 | **否** | monster | monster |
| 26.60.5 | 是 | **否** | monster | monster |

结论：

```text
按实体 type_family/“monster 标签”口径：
  正式版 26.30 起没有 monster 标签。

按生成分类口径：
  spawn_category 和 spawn_rules 的 population_control 仍为 monster。
  两者不是同一个字段，不能混称。
```


```text
Sulfur Cube：weight 150，群体 2~4，任意亮度
Slime：      weight 100，仅 slime chunk，群体 1
```

关键区别：

- 硫方怪只要求硫黄洞穴群系 + 生成空间，**不要求 slime chunk**；
- 史莱姆要求 slime chunk；
- 两者都按 monster 类别参与生成/密度限制；
- 硫方怪是 passive 行为，但生成机制按 monster 处理；
- 在 slime 农场里它会被一起刷出、被收集/占位，不产黏液球；
- 它不会按“只生成史莱姆”的假设自动消失。

在“瞬间处理、双方都不留下实体”的假设下，硫方怪不会占住 cap，但它会
**抢走生成权重**。因此不再用“排除”或“猜比例”两种粗糙做法，而应直接乘
生成权重占比：

```text
P_slime(y) = W_slime / (W_slime + W_sulfur)      // 该层只考虑史莱姆+硫方怪
```

正式版 Bedrock 26.30～26.60 的硫黄洞穴数据：

```text
W_sulfur = 150（群体 2~4）
W_slime  = 100（仅 slime chunk，群体 1）
P_slime  = 100 / (100 + 150) = 0.4
```

注意：

- 这是“该生成位置已经落在 slime chunk、且只剩史莱姆和硫方怪两个候选”的口径；
- 如果还纳入其他怪物，分母要加它们的权重，P 会更低；
- 硫方怪不要求 slime chunk，而史莱姆要求，所以只在 slime chunk 地面上
  比较两者的生成权重；
- 如果农场地板铺到非 slime chunk，硫方怪仍会刷，但不增加史莱姆；
  此时它不降低 slime 的绝对产出，但降低“单位农场体积的史莱姆效率”。

26.20 是实验版，不纳入正式版；26.30 起才有正式版硫方怪竞争模型。

因此：

```text
非硫黄洞穴层：P_slime = 1
硫黄洞穴层：  P_slime = 100/(100+150) = 0.4（仅两者）
其他不可刷层： P_slime = 0
```


##### C. 结论

你指出得对：

```text
“只生成史莱姆”不能推出“群系权重全为 1”。
```

必须保留：

1. 逐层群系允许性（蘑菇岛/深暗/河流等）；
2. 26.20+ 硫黄洞穴的硫方怪污染判定。

这两项不参与“层数概率”，但直接影响哪些层算有效、候选点是否可用。

#### 10.6.6 仍需说明的边界

虽然上述简化成立，仍要保留两个工程提醒：

1. **3 格空气是极限值**：实际生成空间按 2.08 判定，3 格刚好够大史莱姆；
   如果层内有任何非空气方块，可能局部失效。
2. **玩家 24 格禁刷球**：如果玩家站在农场内部，附近约 6 层会被压制；
   这部分要么留空，要么把 AFK 点放在农场外/上方，不能直接忽略。

### 10.7 固定农场形状时的最佳挂机点

如果农场形状已经固定，候选点的“平均效率”不再是固定值，而是
**AFK 点 p 的函数**，可以离线计算并优化。

#### 10.7.1 实际激活区域不是纯圆/球

Bedrock 的生成范围同时受：

```text
1. 24 格最小距离（禁刷球）
2. R_max 格最大距离（模拟距离 4 时 44；模拟距离 >=6 时 128）
3. 模拟距离对应的“被模拟区块”范围
4. 区块中心/边缘的模拟状态
```

因此实际可生成区域是：

```text
三维球壳/圆柱 ∩ 模拟区块范围的竖直拉伸
```

在水平截面上表现为：

```text
圆弧 + 区块边界形成的直角/菱形边界
```

不是单纯的一个圆环。

对模拟距离 >=6，当前规则还包含：

```text
曼哈顿距离 <= n-1 个区块
```

与 128 格球相交后，角落会被切掉；模拟距离 6 时形成
“圆/圆环 ∩ 菱形区块范围”的形状。

#### 10.7.2 固定农场的目标函数

设：

```text
F_y = 第 y 层固定农场的有效格集合
c = 农场中的候选格
p = AFK 点（玩家中心）
S(p) = p 周围的模拟区块 mask
R(p) = 版本/模拟距离决定的最大刷怪半径
```

则第 y 层的贡献：

```text
A_y(p) = Σ_{c ∈ F_y}
           [ 24² <= |c-p|² <= R(p)² ]
         * [ chunk(c) ∈ S(p) ]
         * B(c) * P(c) * S_structure(c)
```

总平均效率：

```text
E(p) = (1 / N_layers) * Σ_y A_y(p)
```

其中：

- `B(c)`：该格三维群系是否允许史莱姆；
- `P(c)`：硫黄洞穴层 = 0.4，普通层 = 1；
- `S_structure(c)`：该层地板/空间是否可生成（本模型固定为1）。

于是“最佳挂机点”就是：

```text
p* = argmax_p E(p)
```

可以精确枚举：

```text
p 的候选：
  - 农场内部所有格；
  - 农场边界外 1~2 个区块（避免 24 格禁刷球吃掉中心）；
  - 每个候选 p 再按区块边界分类（同一区块内 chunk mask 不变）
```

对每个 p 计算 E(p)，取最大即可。

#### 10.7.3 为什么固定形状后能算

因为农场集合 `F_y` 是固定的：

- 不需要再搜索“农场中心”；
- 只剩 AFK 点 3 个自由变量（x,z,y）；
- chunk mask 只随 `p` 的区块变化，块内移动只会改变圆/球边界；
- 可对每一层用前缀和/位掩码快速计算面积，再枚举 p。

复杂度可控：

```text
候选 p：农场边界外扩约 128 格、步长 1~4 格
每层：F_y ∩ 球壳 ∩ chunk mask
层数：26 或 10
```

#### 10.7.4 对现有算法的修正

现有 `HeightRefiner`：

- 用纯 2D 环带/3D 球壳；
- 没有模拟区块 mask；
- 把 AFK 点固定在农场中心附近；
- 用单层 H 代替多层平均。

新算法应改为：

```text
固定 F_y
→ 枚举 p = (x, z, y)
→ 每层计算 F_y ∩ 球壳 ∩ 模拟区块 mask
→ 平均 E(p)
→ 输出 p* 及逐层贡献
```

这样“最佳挂机点”是**固定农场形状下的精确优化结果**，不再依赖固定 Y 或中心假设。

### 10.8 本轮实现落点（3.16.x 开发）

已落地的代码：

```text
src/core/BedrockFarm.h/.cpp
  - parseVersion: 1.18 世界高度、26.30+ formal sulfur cube
  - 26/10 层（4 格 pitch、3 格空气）
  - 逐层 biomeAtY 允许性；1.18 前不误用 Java 3D 群系
  - sulfur_caves 层 P=0.4（26.30+ 正式版）
  - 24..R 球壳 ∩ 模拟区块 taxicab mask
  - 固定 footprint 下枚举 AFK (x,z,y)，输出平均有效面积
src/core/BiomeMap
  - genAreaAtY / BiomeWeightGrid(..., blockY)
src/core/AfkPlanner
  - biomeSampleY（默认 39）
src/core/HeightRefiner
  - biomeSampleY；Java 环形的第二遍按最终平台层采样
src/gui/mainwindow
  - Bedrock 环形搜索最终按多层平均效率重排
  - Java 多人农场权重采样改为实际平台层 Y=-63
src/gui/services/BedrockRiverFilter
  - 查询 Y=38；只排除 river / 正式 Bedrock 权重 0 的群系；保留 frozen_river
```

仍需后续调优：

- AFK 点枚举目前是粗网格 + 局部细化，未做全局最优证明；
- 模拟区块 mask 采用 taxicab n-1，尚未覆盖“边缘未完全包围区块”细节；
- 硫方怪 P=0.4 是仅考虑史莱姆+硫方怪的权重比，其他怪物按题目假设忽略；
- 1.18 前 Bedrock 群系仍未接入独立旧版基准。

## 11. 来源

- [Minecraft Wiki: Slime](https://minecraft.wiki/w/Slime)
- [Minecraft Wiki: Mob spawning](https://minecraft.wiki/w/Mob_spawning)
- [中文 Minecraft Wiki: 生物生成（Bedrock 从高到低遍历、无深度概率）](https://zh.minecraft.wiki/w/%E7%94%9F%E7%89%A9%E7%94%9F%E6%88%90)
- [Java 多人农场固定平台层 Y=-63（本项目 3.15.5 文档）](../3.15.5/afk_min_player_coverage.md)
- [Minecraft Wiki: Simulation distance](https://minecraft.wiki/w/Simulation_distance)
- [Minecraft Wiki: Frozen River](https://minecraft.wiki/w/Frozen_River)
- [Minecraft Wiki: River](https://minecraft.wiki/w/River)
- [Minecraft Wiki: Bedrock Edition 1.18.0](https://minecraft.wiki/w/Bedrock_Edition_1.18.0)
- [Minecraft Wiki: Bedrock Edition 1.19.10](https://minecraft.wiki/w/Bedrock_Edition_1.19.10)
- [Minecraft Wiki: Bedrock Edition 1.20.15](https://minecraft.wiki/w/Bedrock_Edition_1.20.15)
- [Mojira MCPE-161245（river / 史莱姆区块）](https://bugs.mojang.com/browse/MCPE/issues/MCPE-161245)
- [Mojira MCPE-153502（failed slime spawn attempts）](https://bugs.mojang.com/browse/MCPE/issues/MCPE-153502)
- [Mojira MCPE-156411（new slime spawn rules）](https://bugs.mojang.com/browse/MCPE/issues/MCPE-156411)
- [Mojira MCPE-119396（flat worlds）](https://bugs.mojang.com/browse/MCPE/issues/MCPE-119396)
- [Mojira MCPE-46274（1.11.1 slime chunks broken）](https://bugs.mojang.com/browse/MCPE/issues/MCPE-46274)
- [Mojira MCPE-49303（1.12~1.16 slime chunks/swamps）](https://bugs.mojang.com/browse/MCPE/issues/MCPE-49303)
- [Mojira MCPE-170073 / BDS-18310（swamp light regression）](https://bugs.mojang.com/browse/MCPE/issues/MCPE-170073)
- [Mojira MCPE-102197（simulation distance 6 spawn）](https://bugs.mojang.com/browse/MCPE/issues/MCPE-102197)
- [Minecraft Feedback: 1.19.10.23 changelog](https://feedback.minecraft.net/hc/en-us/articles/6944215774349-Minecraft-Beta-Preview-1-19-10-23)
- [B 站：基岩版刷怪机制实测（26.52）BV1sMxH6qEAV](https://www.bilibili.com/video/BV1sMxH6qEAV)
- [B 站专栏：MCBE 生成机制讲解（1.16.40）cv12809481](https://www.bilibili.com/read/cv12809481)
- [slime-finder-pe（旧版逆向实现）](https://github.com/depressed-pho/slime-finder-pe)
- [Mojang/bedrock-samples（原版 spawn_rules/slime.json）](https://github.com/Mojang/bedrock-samples)
