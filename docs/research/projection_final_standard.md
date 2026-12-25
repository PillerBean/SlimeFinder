# Java 史莱姆农场投影：冻结标准（round 14，随 v3.18.4.0 Pre-release 测试版发布）

自 round 10 起投影几何/命名格式冻结。Round 12 加入 Java 1.14.4+ 猪人诱杀与基岩填充预设；Round 14（2026-12-25，随 v3.18.4.0 Pre-release 测试版发布）按用户新给定结构把猪人诱杀改为 **1×1 竖柱**（F 地狱岩 / F+1 凋零玫瑰 / F+2 海龟蛋）；主平台/传送门/岩浆/命名规则不变。

## 文件 / 区域

- 区域固定 **273 × 6 × 273**；原点 placement = AFK − 136（X/Z），Y = 该版本 baseY。
- 文件名：`<placementX>_<placementY>_<placementZ>.litematic`（十进制下划线；无额外点号）。
- Metadata：
  - `Name` = `placementX,placementY,placementZ`；
  - `Author` = `s<seed> <堆|切|棋> <Java版本>`；
  - `Description` 记录全部统计与规则键。
- `Metadata.Description` 的可选世界生成记录（几何不受影响）：`worldgen=default_or_amplified|large_biomes|single_biome`；单一群系再加 `singleBiome=<name>`。文件名不改，仍只含 placement 坐标。
- 可选底层填充：白染色玻璃 / 普通玻璃 / **基岩 `minecraft:bedrock`** / 自定义方块 ID；`fill=` 记录实际选择。
- 支持的 Java 版本（21 个）：26.3 / 26.2 / 26.1 / 1.21.11 / 1.21.9 / 1.21.6 / 1.21.5 / 1.21.4 / 1.21.3 / 1.21.1 / 1.20.6 / 1.19.4 / 1.19.2 / 1.18.2 / 1.17.1 / 1.16.5 / 1.16.1 / 1.15.2 / 1.14.4 / 1.13.2 / 1.12.2。Litematic v4/5/6/7、DataVersion、旧版扁平化前的方块名由版本 profile 处理。

## 平台 / 24 / 外圈

- 球心：`(afkX+0.5, afkY, afkZ+0.5)`（AFK 方块中心 X/Z + 玩家脚部 Y）。
- 尝试点：平台方块顶面中心 `(gx+0.5, F+1, gz+0.5)`。
- 刷怪平台黑曜石 = 选中史莱姆区块 ∩ `24² < d² ≤ 128²`（严格三维球壳）；24 内没有黑曜石。
- 24 球内：`d²≤24²` 全闭合，只铺底层填充材料或岩浆；无空气洞、无黑曜石。
- 外圈游走缓冲：水平半径 = `sqrt(128²−H²) + 8`（H = AFK 高出平台顶面的高度）；填到该圆为止。
- 外圈最外圈全部填充；不铺整圈岩浆。
- 岩浆只围绕**真正刷怪平台**的 8 邻域铺 1 格；门框/底框外伸不再额外包第二层岩浆。切门/棋盘 `solid==platform`，岩浆规则不变。

## 三种架构

| 架构 | 规则 |
|---|---|
| 堆门式 | 每区块 6 门；门内传送门长 **15**；远端门框移到区块末格外 1 格，与下一区块起始门框共用；完整门框/底框/门顶/地毯可越出平台 ≤4 格，**不随平台裁剪**；平台不因门覆盖被裁；仅保留 y0 基座为黑曜石/岩浆的传送门柱。 |
| 切门式 | 无门框；每区块 6 条门带，每条长 **15**，位于 `t=0..14`；基座过滤；**零兜底**；相邻连续门带 4 连通组合并，组包围盒 ≤21。 |
| 棋盘式 | 无门框；平台内按周期 100010001 / 001000100 铺单格门；边界漏覆盖用 2×2 大传送门块兜底（按种子可能为 0）；基座过滤。 |

## 可刷怪面积

- 只计平台格中 `24² < d² ≤ 128²` 且尝试点上方 3×3×3（y=F+1..F+3）无碰撞方块的格；允许空气/传送门（MC-79212）。
- 分母 = 当前 H 的球壳水平截面积。
- 平台边缘的岩浆环、外圈填充、门框、24 内格均不计入可刷怪面积。

## 猪人诱杀（仅 Java 1.14.4+）

- 结构（每站点 1 个竖直柱）：`F` = 地狱岩（替换该格原有的底层填充）；`F+1` = 凋零玫瑰；`F+2` = 海龟蛋（`eggs=1,hatch=0`）；`F+3..F+5` 空气。
- 单格站点必须位于**非史莱姆区块**、在 24<r≤128 的硬球壳 `boundaryMask` 内（不占用外圈 walk apron）；原格必须是普通填充地面且 y1..y5 全空气；不压平台/岩浆/传送门/门框。邻居 8 格不动。
- 目标：全部选中史莱姆区块刷怪平台格；按海龟蛋 23 格水平 / 3 格垂直（47×7×47）吸引范围做贪心覆盖；所有审计种子均 **100% 覆盖**。
- seed52/H5：14 柱；seed12345/H5：16 柱（AFK 0,0）或 19 柱（AFK -136,-24）；seed114514/H0：30 柱。
- 同 seed/AFK 下三种架构、两个 portal 朝向使用同一组站点。
- 1.13.2（仅有海龟蛋、无凋零玫瑰）与 1.12.2（两者皆无）不生成 trap；Metadata 写 `piglinTrapSupport=requiresJava1.14+; piglinTraps=0`。
- Metadata（≥1.14.4）：`piglinTrapNetherrack=<N>`、`piglinTrapRoses=<N>`、`piglinTrapEggs=<N>`、`piglinTrapShape=1x1Column(netherrack@F,rose@F+1,egg@F+2)`；覆盖/领地键不变。
- 每柱 3 个非空气方块（地狱岩替换原填充：净增 2 块），不再有 3×3 玫瑰环；平台、传送门、usable、岩浆不变。
- 几何审计同时验证：每柱 F/F+1/F+2 三层同坐标、非史莱姆区块、24..128 环带、F+3..F+5 空气、无额外 trap 块、覆盖全部平台格。

## 验收

```text
slime_tests --unit
py -3 scripts/qa/verify_projection_geometry.py
py -3 scripts/qa/verify_projection_versions.py
py -3 scripts/qa/verify_projection_standard_all_versions.py
py -3 scripts/qa/check_ui_text.py
py -3 scripts/qa/audit_corruption.py
```

`verify_projection_standard_all_versions.py`：21 个 Java 版本 × 3 架构 = 63 个真实导出，全部按 seed52/H=5 的标准统计校验（堆门 usable 3160、切门 3846、棋盘 3846，以及零/既有兜底与 273×6×273 区域）。

Round 14 起该审计额外校验：≥1.14.4 的版本 seed52 增加 14 组 1×1 柱（净增 28 块）；1.13.2/1.12.2 保持原总量；并逐柱校验 `netherrack@F/rose@F+1/egg@F+2`。低世界（1.14.4..1.17.1，baseY=0）F 柱根在 y=0；1.18+ 在 y=-64。
