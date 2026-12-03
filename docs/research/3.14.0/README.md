# SlimeFinder 3.14.0 内部研究索引

本轮目标：压缩 Java 环形密度搜索（k3 基准）耗时；禁止结果缓存复用、提前停止；内部开发不发布。

| 文件 | 内容 |
|---|---|
| `feasibility.md` | 正式开发前的学术级可行性评估（问题/成本/候选/风险/go-no-go） |
| `research_log.md` | 时间线、命令、原始结果、bug 与修复记录 |
| `threshold_validation.md` | 6 个 seed 的 threshold 0.18 vs 0.20 质量/耗时补充验证 |
| `algorithm_candidates.md` | 已实现/未实现算法原则、阈值质量验证、否证清单 |
| `kernel_audit.md` | GPU 预筛 kernel 审计：成本模型、R1–R5、LDS/occupancy |
| `../../benchmarks/2026-12-04_3.14.0_ring_prescan.md` | 正式 A/B 基准与验收 |

结论：全图 seed=-8180004378910677489 从 190,604.1 ms 降至 143,562.1 ms（-24.7%），
center/blocks/weight 逐字段一致；内部分支 `flow-314-ring-density`，未 push、未打包、未发布。
