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

  - 已完成（`h1-deep-3155`，base `b2b1be3`）：H1 全图预筛深度精确优化 K2（按列 tail 表 + 两行批量
    填充 + LDS bank padding）：GPU 预筛四分之一图 -13.5%~-13.9%、半图 -15.2%、全图 -15.5%
    （预筛 113.3~116.0 s → 95.7~98.5 s）；内核级 -17.5%；4000 预筛种子 SHA256 逐位一致、
    半图 6,004,851 条命中多重集逐条一致；负结果（宿主流水线上限 1.43%、占用实验、算法级预筛否定）
    一并记录。详见 `docs/research/3.15.5/h1_deep_perf.md`。


## 第二轮深度优化（已完成）

- A6 AFK 最少人数覆盖第二轮（`afk-cover-3155`，已合并）：
  - dense256：5→4，下界4，**已证最优**；真实 biome seed 4人下界4，已证最优；
  - 10 组真实配置：4,4,5,4,5,4,5,7,10,8 → 4,4,4,4,4,4,5,6,8,6；6/10 达到独立集下界；
  - 完整覆盖/0 禁刷违规/raw 得分逐位一致；后处理约 4.4–5.4ms/方案；已合并。
- A7 H1 全图预筛第二轮（`h1-deep-3155`，已合并）：
  - 内核填充阶段重写（tail table/LDS bank padding/两行批量）；内核 -17.5%，产品预筛半图 -15.2%，全图 A/B 记录 -15.5%；
  - 4000 种子 SHA256/命中多重集/最终质量字段逐位一致；已合并。
- 合并后全量构建、unit、multi-farm、fast GPU、kernel、K3、ref91、GUI GPU 关/开、check_ui_text、audit 全部通过。

## 第三轮（进行中）

- A8 单人农场 CPU/GPU 深度第二轮（精确，质量不降）：候选上界剪枝、GPU ring pattern/进一步 H1、宿主开销。

## 第二轮单人农场 CPU/GPU 精确优化（A8）

- 已完成（`singlefarm-deep2-3155`，base `680c24a`）：CPU 环形规划第二轮科研级精确优化
  （整行 64 位打包判定 AVX2 + 占用图按字遍历；桶条目携带权重/列带对齐余数并删除整幅权重数组；
  列带边界 LUT；散射内层索引递减 + 精确快除法消除每核项 idiv；局部 top-M 命中最大堆取代全量
  命中收集/排序；pickSpread 排序键化 + 过滤下推；refineChunk 建窗+稀疏表一遍完成）。
  热态 `--bench-ring` A/B：加权 400/1000/2000 = **-50.2%/-50.8%/-47.9%**，无权重
  **-49.7%/-50.6%/-43.1%**，候选密集 400/1000/2000 = **-28.8%/-26.3%/-27.8%**，
  R=192 加权/候选密集 = **-42.2%/-30.1%**；冷启动 -15%~-43%。22 用例全输出（topN=200 全部
  候选逐字段 + 严格统计）SHA256 **22/22 逐字节一致**；GPU 代码零改动，四分之一图生产流程
  A/B 预筛 +0.25%（噪声内）、质量字段 10/10 一致、CPU plan -18.6%。
  负结果/未采纳：refine 累加 AVX2 化（后续）、桶内存复用池、冷启动核积分图重建、
  GPU 新方向（H1 K2b 已 -17.5%）。详见 `docs/research/3.15.5/singlefarm_deep2.md`。


## 收尾结果

- 第二轮单人农场 CPU 精确优化（A8，`singlefarm-deep2-3155`，已合并）：
  - 热态 plan 400/1000/2000：6.22→3.10 / 10.67→5.25 / 18.42→9.60 ms（约 -48%~-51%）；
  - 候选密集 -26%~-29%；R=192 -42%；22/22 全输出 SHA256 逐字节一致；
  - GPU 四分之一图预筛 529.7→531.0ms（噪声内），质量字段 10/10 一致。
- 最终 H1 全图基准：total 94.69s / prescan 93.24s / blocks=14739 / weight=14598.356；对照社区归一化 4060L 约 129.6%。
- 合并后最终回归：clean build、unit 45、multi-farm 全部、fast GPU、kernel 16/16、K3、reference 91/91、GUI GPU 关/开 [UI315] ALL PASS、check_ui_text（1353×3）、audit CLEAN、run_all_tests -SkipGui 通过。
- 研究与临时 worktree/分支已清理；开发分支 `flow-315-5` 已推送；回滚点 `rollback/pre-3155` 与 `backup/pre-3155` 保留。
- **未打包、未改 version.json/version-beta.json、未发布。**


## 最终冻结验证（收尾）

- HEAD `881772b`，最终 clean-first 全量构建 exit 0。
- 最终 `slime_tests --unit`、kernel 16/16、reference 91/91 通过；GUI GPU 关/开 `[UI315] ALL PASS`；`run_all_tests -SkipGui` 全部通过。
- 最终独立审计：`audit_corruption` CLEAN、`check_ui_text` 1353×3、无冲突标记、无打包/版本清单改动、无临时二进制入库。
- 回滚点已推送远端：`backup/pre-3155` 与 tag `rollback/pre-3155` = main base d610ef6。
- 研究 worktree/分支已关闭；根目录 .obj、build/selftest_*、临时日志已清理。
- 仅提交代码/文档；未打包、未发布。
