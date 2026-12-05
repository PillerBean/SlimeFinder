# 3.15.5 i18n 未引用 key 清理

- 分支：`i18n-clean-3155`
- 只删除源码中未被引用的 key；内部诊断/日志/自检中文按项目规则不进入 i18n。
- 动态引用保守保留；源码扫描 + `check_ui_text.py` 校验。
- 结果：1545 → **1348 keys**，三语言 key 集合一致；`check_ui_text.py`：`1348 keys x 3 languages; 1250 referenced keys present; help assets present`。
- 被删 key 中仅有的源码“命中”是 `ui.cache.download.available`（实为 `availableCount` 子串）和 `ui.allow_homogeneous`（实为 `_label/_tip` 子串），均非真实引用。
