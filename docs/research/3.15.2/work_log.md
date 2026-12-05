# 3.15.2 工作日志

## 2026-12-05

- 建立 3.15.2 开发分支；版本元数据从 3.15.0 升至 3.15.2。
- 锁定本轮需求（见 requirements_locked.md）。
- 后续按 UI/单位、挂机点建模、快速档质量、暴力精确优化并行推进并记录。
- 挂机点（afk-3152）：新增 `core/MultiFarmTools`（24 格 3D 禁刷球全局并集、128 格激活球、
  区块中心水平 128 规则、自动 Y=39、后处理优化器）；精确档/快速档接线；`MultiFarmPlan`
  追加 effectiveScore/suppressedScore/unactivatedScore/toolY/spawnPlaneY/coverageExact；
  新增/扩充测试（`slime_multi_farm_tools_tests`、`slime_multi_farm_tests`）；研究记录见
  `afk_spawn_model.md`。旧 Y=-63 在"刷怪平台层 39"假设下有效覆盖仅约 55% 的证据见该文 §7.5。
