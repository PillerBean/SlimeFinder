# 3.15.5 工作日志

- 起始时间：2026-12-05 23:15（Asia/Shanghai），7 小时网络在线开发窗口。
- 回滚点：
  - `rollback/pre-3155` tag = d610ef6
  - `backup/pre-3155` branch = d610ef6
- 开发分支：`flow-315-5`
- 原则：只提交代码，不打包；并行开发；中途不停止；结束后清理临时文件。

## 并行工作流

- A1 `i18n-clean-3155`：移除未引用 i18n key（保守扫描，动态引用保留）。
- A2 `afk-minplayers-3155`：多人农场挂机点最少人数完整覆盖，高版本 Java 门槛，平台 Y0=-63，假人 Y=-38，二维等半径圆盘覆盖。
- A3 `fast-gpu-3155`：FastFullMap 真实 GPU 支持（先 spike，后实现可行路径）。
- A4 `compat-audit-3155`：v3.13.18→3.15.5 配置/缓存兼容、安装包预防性审计、发布 checklist。
- A5（后续）：CPU/GPU 单人农场科研级优化，质量不降、只降计算量。
  - 已完成（`singlefarm-research-3155`，base `4f90baa`）：CPU 粗扫「按线程直接分桶」（1000/2000 档
    `plan` -10%~-20%，全输出 SHA256 12/12 一致）+ 种子路径跳过卷积核构建；GPU `java_hit_incr`
    指令级精简（H1 预筛四分之一图 -9.3%、半图 -10.3%，4000 预筛种子 SHA256 逐位一致）。
    详见 `docs/research/3.15.5/singlefarm_exact_perf.md`。


## 完成记录（第一轮并行）

- A1 i18n：1545→1348 keys（后随 3.15.5 新增 5 个用户可见 key，当前 1353×3），check_ui_text OK，已合并。
- A2 AFK 最少人数覆盖：Java1.18+ 门槛、平台 -63、假人 -38、二维圆盘完整覆盖；真实种子 raw 得分逐位一致，假人 6→4；单元/集成/GUI 通过，已合并。
- A3 FastFullMap GPU：中范围全局 GPU 得分表（1024 half: 550→372ms，score 一致），全图局部 GPU 瓦片（5s: 25602.73→27093.92，样本 11639→25143），真实 GPU `used=1`；已合并。
- A4 兼容/安装审计：v3.13.18 配置/缓存矩阵、安装包 69 项静态校验、发布 checklist；修 `cfgBool` 尾部空白解析；已合并。
- A5 单人农场精确优化：CPU plan 1000² 14.1→12.6ms、2000² 23.5→18.8ms；GPU H1 半图 9191.6→8243.3ms（-10.3%）；CPU 12/12 SHA 一致，GPU 4000 seed SHA 一致；已合并。
- 合并后全量构建/单元/多人农场/fast GPU/kernel/K3/ref91/GUI GPU关开/check_ui_text/audit/run_all_tests -SkipGui 全部通过。

## 继续研究

- A6 AFK 最小集合覆盖进一步优化（精确/下界/候选中心），目标进一步减少假人数。
- A7 H1 全图 GPU 预筛深度优化，目标 >5% 且精确。

## 发布准备

- 稳定版版本号、Release Notes、版本元数据与发布包按用户指示在收尾阶段决定；本轮不打包。
