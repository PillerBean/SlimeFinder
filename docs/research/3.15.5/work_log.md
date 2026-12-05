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
