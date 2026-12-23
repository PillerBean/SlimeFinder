# 基岩版「棋盘多层式」农场模型（v3.18.2.0 后本地更新）

> 适用范围：**Bedrock 1.18+** 单人/多人农场规划的后处理效率模型（`BedrockFarmAnalyzer`）。
> **不是 Java Litematica 投影架构**；投影导出不提供此架构。

## 规则（经用户确认）

- **平台层**：从 `F=-64` 开始，每 3 格空气、层高 4 格：
  `-64, -60, -56, …, -4`，共 **16 层**；`floorY = F + 4k`。
- **传送门**：每层在平台上方 1 格（`portalY = floorY + 1`，即 `-63..-3`）铺**整面 X-Z 棋盘**：
  - 世界坐标 `(x + z)` 为偶数 → 单格 `nether_portal`（无门框）；
  - `(x + z)` 为奇数 → 不铺传送门（保留平台/刷怪面）；
  - 3×9 示例：`101010101 / 010101010 / 101010101`；全局世界坐标锚定，不随 AFK 重定相位。
- **高度封顶**：只建到最高传送门 `Y=-3`。基岩版部分版本中，地狱门方块 `Y>0` 会随机刷新僵尸猪灵；因此总高度到 `Y=0` 临界位置为止（`portalY ≤ 0`）。
- **1.18 前**：世界最低 Y=0，无法容纳该架构；保留旧版多层模型（10 层，Y=0..36，旧口径）。
- **效率口径**：整层面积全部计入（棋盘只改变传送门布局，不把 1 格当作非刷怪面积）；沿用群系权重、硫黄洞穴 0.4 竞争、24–128 三维球壳、模拟区块 taxicab mask。
- **挂机点**：按最终多层平均效率综合搜索（粗搜 + 局部细化），不再沿用旧 26 层模型或固定 Y 的挂机点；`afkX/Y/Z` 随新层集与新效率重算。

## 与旧模型的差异

| 项目 | 旧模型（26 层全平台） | 新模型（棋盘多层式） |
|---|---|---|
| 1.18+ 平台层 | -64..36，26 层 | -64..-4，**16 层** |
| 1.18+ 最高传送门 | 37 | **-3**（≤Y0） |
| 棋盘 | 无 | `(x+z)` 偶棋盘，每层整面，单格门 |
| 1.18 前 | 10 层旧模型 | 保留 10 层旧模型（新架构禁用） |
| 效率面积 | 整层 | 整层（不变） |
| AFK 点 | 按26层平均效率 | 按16层新层集与新布局重算 |

## 代码位置

- `src/core/BedrockFarm.h/.cpp`
  - `checkerPortalAt(worldX, worldZ)`：世界坐标 `(x+z)` 偶 → 传送门；
  - `layerFloorYs(ver)`：1.18+ 返回 -64..-4（16），1.18 前返回 0..36（10）；
  - `analyze()`：层集、效率、AFK 点；`BedrockFarmResult` 增加 `architectureId/architectureName/layerPitch/lowest.../highest...` 字段；
    - 1.18+：`architectureId="checker_layered"`, `architectureName="棋盘多层式"`；
    - 1.18 前：`architectureId="classic_layered"`, `architectureName="旧版多层式"`。
- `src/gui/mainwindow/MainWindowRingMap.inc`：QML Bedrock 环形候选后处理调用新模型并重排；
- `src/gui/dialogs/AfkDialog.cpp`：经典挂机点对话框使用同一模型，结果摘要追加架构说明；
- `src/ui_qml/pages/SearchPage.qml`：Bedrock 农场规划面板显示“棋盘多层式”规则说明；
- `tests/unit/test_slime.cpp`（组 46）：层数、层/门 Y、棋盘奇偶（含负数）、AFK 范围与旧版兼容。

## 固定测试示例（seed=0，中心 0/0，allSlime，26.60，模拟距离 8）

```text
1.18+  棋盘多层式: 16 layers (-64..-4), portals -63..-3,
       AFK=(0,-43,0), activeLayers=16, average=25184.0, total=402944.0

1.17   旧版多层式: 10 layers (0..36),
       AFK=(0,1,0), activeLayers=10, average=27136.0, total=271360.0
```

- 新模型中 AFK Y 从旧模型的固定高度参考改为按 16 层最终效率重算；示例点在 0,-43,0。
- 实际结果的 AFK X/Z 由原有候选加粗搜/细化决定；棋盘相位按世界坐标固定。

## 边界与未做

- 棋盘布局仅写入 Bedrock 多层效率模型与文档/说明；**不生成 Litematica 投影**。
- 1.18 前新架构禁用；仍用旧 10 层模型。
- 本次为本地更新，未变更版本号、未重新发布 Release（仍以 v3.18.2.0 Pre-release 为已发布测试版）。
