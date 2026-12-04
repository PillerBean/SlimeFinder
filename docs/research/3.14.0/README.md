# SlimeFinder 3.14.0 内部研究索引

本轮目标：压缩 Java 环形密度搜索（k3 基准）耗时；禁止结果缓存复用、提前停止；内部开发不发布。

| 文件 | 内容 |
|---|---|
| `feasibility.md` | 正式开发前的学术级可行性评估（问题/成本/候选/风险/go-no-go） |
| `research_log.md` | 时间线、命令、原始结果、bug 与修复记录 |
| `threshold_validation.md` | 6 个 seed 的 threshold 0.18 vs 0.20 质量/耗时补充验证 |
| `h1_impl.md` | H1 认证式两级预筛实现与半/全图证据（flag 默认关闭） |
| `h2_validation.md` | H2 β_max 认证探针实现与全图 cert=1 结果 |
| `h1_h2_cross_validation.md` | H1/H2/H1+H2 交叉验证矩阵（H1 128.0s；H1+H2 141.4s cert=1） |
| `algorithm_ui_simplification.md` | 撤除同定位落后算法（密度保守/环形预筛精修）及兼容映射 |
| `algorithm_candidates.md` | 已实现/未实现算法原则、阈值质量验证、否证清单 |
| `kernel_audit.md` | GPU 预筛 kernel 审计：成本模型、R1–R5、LDS/occupancy |
| `../../benchmarks/2026-12-04_3.14.0_ring_prescan.md` | 正式 A/B 基准与验收 |

结论：全图 seed=-8180004378910677489 从 190,604.1 ms 降至 143,562.1 ms（-24.7%），
center/blocks/weight 逐字段一致；内部分支 `flow-314-ring-density`，未 push、未打包、未发布。
