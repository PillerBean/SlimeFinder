# src/gpu/experimental —— 已废弃的 GPU 密度匹配实验（v3.3.1 快照）

> 状态：**已废弃（v3.15.0）**。方形密度搜索已从引擎删除，`GpuScan::matchDensity`、
> `DensityMatchParams`、单元测试 [17]/[18] 与独立自检 `gpu_density_selftest.cpp`
> 均已随之一并删除；本目录仅保留历史 `.wip` 快照，**不加入 CMake 构建**，
> 不参与 `slime_gpu` / `SlimeFinder.exe` / `slime_tests.exe` 的编译与链接。

## 文件说明（均为 2026-09-20 中断时的原始快照，未做清理）

| 文件 | 内容 | 说明 |
|---|---|---|
| `slime_kernel.cl.wip` | OpenCL 内核（扫描 + 密度三段流水线） | 含 `scan_java_bitmap` / `scan_bedrock_bitmap` / `density_count_emit` 等密度内核；扫描内核 `scan_java_slime` / `scan_bedrock_slime` 为 v3.3.0 起长期验证通过的实现 |
| `GpuSession.h.wip` / `GpuSession.cpp.wip` | 主机侧会话（设备/上下文/队列/内核编译/扫描/密度匹配/分块） | `matchDensity()` 主流程、按显存自动分块（上限 512MB）、取消检查、`DensityDebugDump` 诊断都在该两个文件里 |
| `GpuScanAdapter.cpp.wip` | 引擎适配器（`scanRect` + `matchDensity` override） | `matchDensity` 把 `slime::DensityMatchParams` 转成 `DensityMatchRequest`，命中密度按 `(float)count/(float)(g*g)` 回填 |

## 历史问题（仅作记录，已不在任何构建路径上）

1. Java 位图内核不正确（自检 `[0a]/[0]` 与引擎不符）；Bedrock 位图一致。
2. `GpuSession::initImpl` 崩溃的根因是构建期缺陷（内核嵌入换行被转义、Ninja 丢弃头文件依赖），
   v3.3.1 已修复，详见 `docs/history/verification_report_v331.md` §5.3。
3. `GpuSession.cpp.wip` 末尾存在未完成的编译错误（中断时的半成品改动）。

保留原因：只作为历史资料，不再恢复。v3.15.0 起 GPU 只负责「区块判定扫描」与
「严格图案流式匹配」，见 `src/gpu/GpuScanAdapter.cpp` / `src/core/SlimeEngine.cpp`。
