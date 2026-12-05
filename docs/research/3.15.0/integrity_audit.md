# 3.15.0 移除后完整性核查报告

日期：2026-12-05  
分支：`flow-315-cleanup`  
起点：`ad5bf40`（密度引擎删除完成）  
核查 HEAD：`b1ab018`（参考对拍 CLI 修复后） + 回归脚本修复

## 结论

- 全目标干净重建成功，无编译/链接错误。
- 单元测试、SIMD 内核、参考实现对拍（严格图案/扫描 91 项）、集成测试、缓存构建/导入/分带、GPU 扫描、GUI 自检全部通过。
- 核查中发现并修复 2 个真实问题：
  1. 模式切换时多人农场结果/地图覆盖层残留，且搜索期间禁用单选按钮会导致农场子类回退；
  2. 密度引擎删除时误删了 `slime_tests` 的参考兼容 CLI，导致 `verify_against_reference.py` 和 `check.ps1` 的参考对拍失败。
- 另修复已失效的 `scripts/qa/run_all_tests.ps1`。
- 未发现其他功能回归；仍有 1 个已记录的环形预筛 GPU/缓存平局差异（见“已知遗留”），与本次清理无代码关联。

## 构建与测试证据

### 干净全目标构建

```text
cmake --build build --target clean
cmake --build build -- -j 10
结果：0 error，全部 300 个构建步骤成功
```

已删除旧构建目录中不属于当前 CMake 目标的过期测试二进制（gpu_cap_real/gpu_resume/gpu_truncation/homogeneous/cache_download 等），避免误跑已删除功能。

### 项目标准门禁

```text
powershell -File scripts/qa/check.ps1 -Level standard -LogDir C:\Temp\sf_checkstd3
build        2s
unit        17s   单元测试全部通过 ✔
kernel     109s   RESULT: ALL PASS
reference   20s   通过 91 项，失败 0 项
gui-off      4s   GUI selftest exit=0
总耗时      152s   退出码 0
```

### 全量回归脚本

```text
scripts/qa/run_all_tests.ps1 -SkipGui
退出码 0
全部回归通过 ✔
```

覆盖：构建、单元、SIMD 内核、参考对拍、13 个集成测试、OCL/基岩哈希/基岩链/预筛对拍探针、真实缓存分带探针。

### 集成测试矩阵

| 测试 | 结果 |
| --- | --- |
| `slime_tests --unit` | 通过 |
| `slime_kernel_tests` | ALL PASS |
| `slime_afk_cancel_tests` | AFK-CANCEL OK |
| `slime_cache_band_tests` | OK |
| `slime_cache_pack_tests` | OK |
| `slime_cache_store_tests` | OK |
| `slime_cache_stream_tests`（本地流式 manifest） | total=2 packets=2 ok=1，退出码 0 |
| `slime_cache_zip_tests`（2 个真实 `.slmz` pack） | imported=2 skipped=0，退出码 0 |
| `slime_hit_estimate_tests` | HIT-ESTIMATE OK |
| `slime_i18n_tests` | i18n tests OK |
| `slime_memory_budget_tests` | RAM-BUDGET ALL PASS |
| `slime_multi_farm_tests` | OK |
| `slime_probability_model_tests` | PROBABILITY-MODEL OK |
| `slime_ring_synthetic_tests` | SYNTHETIC-RING OK failures=0（约 196s） |
| `slime_search_job_tests` | SEARCHJOB ALL PASS |
| `slime_timing_estimate_tests` | 校准样本通过 |

### 功能探针

| 探针 | 结果 |
| --- | --- |
| GUI 自检 GPU 关 | `[UI315] ALL PASS`，exit=0 |
| GUI 自检 GPU 开 | exit=0，`scripts/qa/gui_selftest.ps1 -GpuOn` |
| 单人环形搜索探针 | ok=1，得到候选与挂机点，exit=0 |
| 多人农场探针 | score>0，2 传送门/4 工具，地图 overlay/UI_OK=1，exit=0 |
| 真实缓存分带探针 | banded/direct/plain 均 10 条结果，hitPoints=65536，exit=0 |
| `slime_ocl_probe` | GPU/CPU 扫描一致，PASS |
| `slime_bedrock_hash_check` | 3/3 version hash OK |
| `slime_bedrock_chain_probe` | chains 8..12 verify=OK |
| `slime_bedrock_biome_query` | Java 1.21.60 查询成功 |
| `cache_prescan_compare` | PLAN PARITY identical=1，RESULT OK |
| 缓存构建工具 | 16 个 pack（1024×1024 对齐）构建成功 |
| 项目完整性审计 | `scripts/qa/audit_corruption.py` → CLEAN，441 files |
| 地图/群系 | GPU 开 GUI 自检日志显示群系分块初始化与地图刷新成功 |

## 修复记录

### 1. 模式切换残留与单选状态回退

- 提交：`8bea54d fix(ui): preserve mode selection and clear stale results when switching modes`
- 问题：
  - 多人农场完成后切到单人/图案模式，结果文本与地图覆盖层仍保留；
  - 搜索期间统一禁用控件会使农场子类单选回到“单人农场”。
- 修复：
  - `setInputsEnabled` 保存/恢复搜索类别、农场子类、平台单选状态；
  - 模式切换时清空结果文本、结果表、地图覆盖层、进度行；
  - 新增 GUI 自检回归项，校验切回单人后结果文本和覆盖层为空。

### 2. 参考对拍 CLI 被误删

- 提交：`b1ab018 test(3.15.0): restore strict reference CLI and trim density reference cases`
- 问题：
  - `verify_against_reference.py` 依赖 `slime_tests` 的扫描/严格图案/`--near` 模式；
  - 删除密度 CLI 时这些模式被整体删除，`check.ps1 -Level standard` 参考对拍失败。
- 修复：
  - 恢复扫描、严格图案、`--near` 三个严格模式下参考 CLI；
  - 参考脚本删除密度用例，保留扫描/严格图案/GUI 排序等价性；
  - 参考对拍由 117 项密度时代用例变为 91 项严格模式用例，全部通过。

### 3. 全量回归脚本失效

- 提交：更新 `scripts/qa/run_all_tests.ps1`
- 问题：路径少一层 `qa`、引用已删除的 `opt_probe*`/审计脚本、缺少 Qt DLL PATH。
- 修复：改为构建 + 单元 + 内核 + 严格参考 + 当前集成测试 + 现有探针 + GUI 自检，并补 Qt PATH。已实际跑通。

## 后续遗留处理（2026-12-05）

- `d4c1791`：修复 K3 预筛 GPU 带内平局次序，`k3_prescan_parity_probe` 全部一致。
- `e391221`：命名统一（`PrescanParams/PrescanSeed/prescanSeeds/windowSize/minCoverage/farmRadio/...`）。
- `6acb02e`：删除 80 个未引用密度/网格/算法 i18n 键、精简 `UiStrings`、更新三语 README。
- 复核：全目标构建成功，单元、内核、严格参考 91 项、多人农场、K3 对拍、GUI 自检通过。

## 已知遗留（非本次清理回归）

1. ~~K3/环形预筛 GPU 与缓存位图对拍在 8192² 生产参数下存在平局取舍差异~~ **已修复（2026-12-05）**
   - 原因：每带 `topPerBand` 边界出现大量 `count=43` 平局，GPU `partial_sort` 只比较 count，平局顺序不确定；
   - 修复：`GpuScanAdapter` 带内排序改为「count 降序、cx 升序、cz 升序」，与 CPU 确定性次序一致；
   - 复核：`k3_prescan_parity_probe` 修复后 2048²/8192² 全用例逐种子一致（8192² 生产参数 227/227），exit=0。
2. ~~命名遗留~~ **已清理（2026-12-05）**
   - 环形预筛统一为 `PrescanParams/PrescanSeed/prescanSeeds/windowSize/minCoverage`；
   - GUI 内部统一为 `farmRadio/coverageThresholdRow/minCoverage`；
   - 删除 3 个语言文件中的 80 个未引用密度/网格/算法文案键，并同步精简 `UiStrings`。
3. **未覆盖**
   - 真实远程缓存下载（只测本地流式 manifest；未访问公网）；
   - 数十 GB 级真实缓存构建；
   - 安装包/发布产物（按要求未打包）。

## 产物位置

- 标准门禁日志：`C:\Temp\sf_checkstd3`
- 全量回归日志：`C:\Temp\sf_regress2\regress-*.log`
- GUI 截图：`D:\DeepSeek harness\MV\work\multi-farm\exhaustive\selftest_fixed.png`
- 集成测试日志：`D:\DeepSeek harness\MV\work\multi-farm\test_matrix`
- 本报告：`docs/research/3.15.0/integrity_audit.md`

## 建议

- 当前 `flow-315-cleanup` 可作为 3.15.0 验收候选；建议在合并 `main` 前再跑一次 `check.ps1 -Level standard`。
- K3 平局差异作为独立问题单处理，不属于本次“密度功能移除”范围。
