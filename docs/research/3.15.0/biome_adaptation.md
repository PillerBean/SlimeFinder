# 3.15.0 群系适配复查

复查时间：2026-12-04

## Java

- 默认/最新 Java 群系版本：`26.3`（cubiomes `MC_26_3`）。
- 版本表：`26.3 / 26.2 / 26.1 / 1.21.11 / 1.21.9 / 1.21.6 / 1.21.5 / 1.21.4 / 1.21.3 …`。
- 调色板已覆盖 26.3 新群系：
  - `187 sulfur_caves`
  - `188 dappled_forest`
  - `189 ice_caves`（26.4 预留，当前不生成）
- 变异群系 ID 已修复：
  - `140 ice_spikes`（不是 dark_forest_hills）
  - `155 old_growth_birch_forest`
  - `160 old_growth_spruce_taiga`
  - `163 windswept_savanna`
  - `165 eroded_badlands`
  - 其余 149/151/156-158/161/162/164/166/167 由 override 覆盖。
- 最低层权重适配（多人农场固定层）：
  - 在 Java 26.3、seed 0、区域 `[-256,256)` 方块、1:4 网格上采样：
    - `y=-63`：7 种群系，unknown 0，权重异常 0；
    - `y=-64`：7 种群系，unknown 0，权重异常 0。
  - 表面大范围扫描：50 种群系 ID，unknown 0。
- 权重表：
  - `dappled_forest`、`ice_caves`：100/515 保守估计（Wiki 尚未收录）；
  - `sulfur_caves`：25/315，并按每群 1 只再做 1/4 折算；
  - mushroom/deep_dark/end/nether 等无价值区域权重 0。

## Bedrock

- 群系版本表包含到 `26.60-26.66`；
- 基岩版权重表按 Wiki：表内群系名义权重相同，蘑菇岛/深暗等为 0；
- 本次重点验证 Java 多人农场，Bedrock 多人农场仍禁用。

## 验证命令与结果

```text
slime_tests --unit
  大范围扫描：50 个群系 ID，未知 0 个
  最低层 y=-63：群系 7 种，unknown=0，异常权重=0
  最低层 y=-64：群系 7 种，unknown=0，异常权重=0
  单元测试全部通过 ✔
```

## 结论

当前 Java 26.3 地图与多人农场最低层权重的群系名称/颜色/权重均未发现 unknown 或异常值；没有需要临时补丁的阻塞项。
