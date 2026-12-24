# 投影导出界面：猪人诱杀统计 + 基岩填充（round 12）

![round12 投影界面（已选基岩）](projection_ui_round12.png)

## 新增

- “底层材料”预设：`白色染色玻璃 / 普通玻璃 / 基岩 / 自定义方块 ID`；基岩对应 `minecraft:bedrock`，自定义输入下标顺延到 3；
- 统计区新增一行：
  - 有 trap：`猪人诱杀 30 组 · 玫瑰 240 + 海龟蛋 30 · 吸引覆盖 14374/14374 (100.00%)`；
  - 1.13.2/1.12.2：`不适用（需 Java 1.14.4+；海龟蛋 1.13+、凋零玫瑰 1.14+）`；
- 规则速览新增：`1.14+：非史莱姆区块布 3×3 猪人诱杀（8 玫瑰+海龟蛋），覆盖全部平台。`；
- `projectionInfo` 新增 `fallbackBlocks`（round11）以及 `piglinTrapSupported / piglinTraps / piglinTrapRoses / piglinTrapEggs / piglinTrapCovered / piglinTrapTarget`；
- 英文/繁中补齐基岩与 trap 相关 8 个新键。

## 实测

- 在真实 QML 窗口中把底层材料切到“基岩”：预览仍显示切门 usable 10494、猪人诱杀 23 组覆盖 10494/10494（100%），无报错；
- 规则卡/统计行/放置基准/按钮在 620 高卡片内全部可见，无重叠；
- 截图见上（1282×892）。
