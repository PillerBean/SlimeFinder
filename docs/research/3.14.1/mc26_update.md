# Minecraft 26.x 地图/群系更新（3.14.1）

> **2026-12-31 后续**：Java 26.4 / 26.4.1 已正式发布并已加入（合并为一类 `26.4`），Bedrock 26.70 因上游群系树未就绪暂缓；见 [java_26_4_update_2026-12-31.md](../java_26_4_update_2026-12-31.md)。下文为 2026-12-04 的历史记录。

日期：2026-12-04
目标：把地图/群系算法更新到当前正式版，并处理 2026 年版本号命名规则变化。

## 版本命名规则

Minecraft 于 2025-12-02 宣布：2026 年起 Java / Bedrock 版本号以年份开头（Java `26.1`、`26.2`…；Bedrock 细分更多，`26.0`、`26.10`、`26.20`…）。
因此：
- 正式版 Java：**26.3（Wilderness Bound，2026-09-15）**；26.4 仅有 snapshots/pre-releases/RC，未正式发布，暂不加入默认。
- 正式版 Bedrock：**26.66（2026-11-18 热修）**；群系树仍使用 26.60 的内容（26.61–26.66 是热修，不新增 btree）。应用显示分组 `26.60-26.66`，查询仍传 `26.60`。

## 实现

- Java cubiomes：改用 **xpple/cubiomes** MIT fork 的 pinned commit `d7321b4892b59efb08a704c233a8e34c44207bc9`（原 Cubitect master 停在 1.21.4）。
  - 只 vendor 群系生成子集：biomes/biomenoise/generator/layers/noise/rng/util/xrms + btree 表；不引入 fork 的 loot/carver/features。
  - 本地补丁：`rng.h` 的 `__builtin_popcountll` 改为可移植 helper，使 MSVC 可编译。
- Java 版本表：新增 26.3/26.2/26.1/1.21.11/1.21.9/1.21.6/1.21.5，并把旧 `1.21 WD` 显示名改为 `1.21.4`（枚举相同，旧 id 27 保留）。
  - **旧 id 不重编号**：新版本使用 28–34，旧 config 的 `settings.mapVersion` 保持有效。
  - 新配置默认 26.3；旧配置若 `mapVersionSchema < 2` 且值为旧默认 0（1.21.3），一次性迁移到最新默认；其他显式版本保留。
- 调色板新增生物群系 id 187 sulfur_caves、188 dappled_forest、189 ice_caves（26.2/26.3/26.4 预留）。
- 刷怪权重新增 dappled_forest / ice_caves 的保守基线（Wiki 尚未收录新群系，按 1.0/515 估计）。
- Bedrock 版本分组标签更新：`1.21.60-26.10`、`26.60-26.66`（查询值不变）。
- 单元测试：默认标签 26.3、版本表含 26.1/26.2/1.21.11/1.21.4、调色板/名称映射。
- 证据：`third_party/cubiomes/VENDORED.md`、`NOTICE`。

## 风险与边界

- xpple fork 是社区维护的单人逆工程成果，**没有游戏内逐位 reference 的 26.x 官方基准**；本版标识为测试版。
- xpple 支持 26.4（尚未正式发布），本版不默认、不提供 26.4。
- Bedrock 26.61–26.66 为热修；假定群系树不变，26.60 的内容覆盖到26.66。26.70 需上游未来更新。
- 旧配置版本 id 迁移只对旧默认 0 生效；显式选择的1.21.3（id0）用户在缺少 schema 时会被迁移到26.3，这是有意的默认升级。
