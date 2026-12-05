# 多语言与 UI 文案隔离（v3.11.0）

## 结构

```text
assets/i18n/
├─ zh-CN.json           # key → 简体中文
├─ zh-TW.json          # key → 繁體中文
├─ en-US.json           # key → English
└─ legacy-zh-en.json    # 旧 UiStrings 翻译表（运行时兼容用）
```

程序目录下的 `assets/i18n` 是**外部文件**，安装包会一起发布；不需要重新编译即可替换文案或增加语言。

## 代码约定

- 所有用户可见文案通过：
  ```cpp
  slime::ui::t("ui.<key>");
  ```
- 代码里不再直接写中文 UI 文案；
- 新增文案必须同时加入 `zh-CN.json`、`zh-TW.json` 和 `en-US.json`（三套 key 集合必须一致）；
- 运行 `py -3 scripts/qa/check_ui_text.py` 检查 key 完整性（发布前必跑）。

`check_ui_text.py`（v3.15.4 起）的硬门禁：

1. 三套语言 key 集合一致、value 非空；
2. en-US 不得含 CJK；zh-TW 不得含简体专用字（保守字集，避免误报合法繁体）；
3. `%N` 占位符编号集合与 zh-CN 一致（不同语言重复/省略同一编号是合法写法）；
4. 源码里 `slime::ui::t("ui....")` 引用的 key 必须存在于语言包；
5. 直接调用 `setText/setToolTip/setWindowTitle/setPlaceholderText` 的文案若带 `%N`，
   必须在同一次调用链里 `.arg()` 格式化（v3.15.3「tooltip 显示裸 %1」回归）；
6. 用户可见文案不得再出现拍脑袋的固定提速/耗时倍数（3.15.3 用户反馈）。

GUI 自检默认固定中文构建界面；需要英文/繁体走查时设置 `SLIME_SELFTEST_LANG=en|zh-TW`
（只影响自检模式）并配合 `SLIME_UI315_SHOT_DIR=<目录>` 抓图。自检断言本身按中文写死，
因此非中文自检不要求 ALL PASS，只用于布局/截图人工复核。

## 增加新语言

1. 复制 `en-US.json` 为 `assets/i18n/<lang>.json`；
2. 翻译所有 value（不要改 key）；
3. 在设置页语言选项中加入该语言（当前已支持 zh / zh-TW / en）；
4. 重启程序生效。

## 不翻译范围（固定简体中文）

以下内容属于内部诊断/开发信息，**不要求支持多语言，固定使用简体中文**：

- `Logger` / `IncidentLog` / `fprintf(stderr, ...)` / 控制台日志；
- GUI 自检断言、探针输出、调试/性能 profile 输出；
- `src/core` 核心引擎返回的错误/诊断字符串（刻意不依赖 Qt）；
- 崩溃转储、异常原始文本、内部状态机诊断。

处理规则：

- 这些字符串**不进入** `assets/i18n/` 语言包，也不属于 i18n 债务；
- 用户可见的外层包装（标题、提示前缀等）可以走语言包；
- 原始诊断细节保持简体中文，便于开发定位与日志检索。

## 已知边界

- 诊断日志、GUI 自检输出、更新说明正文不属于 UI 文案，仍保留中文；
- 核心引擎（`src/core`，刻意不依赖 Qt）产生的错误字符串保持中文诊断文本；这是**设计选择**，
  不是待办债务。GUI 可翻译外层「搜索失败」前缀，原始错误正文不翻译；
- 程序级 `QApplication::setApplicationName` 品牌名保持中文（窗口标题本身走语言包）；
- 英文翻译由旧翻译表 + 机器翻译补齐（1500+ 个 key 均有英文），术语可后续人工润色。

