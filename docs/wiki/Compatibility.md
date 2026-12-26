# 系统兼容性

> 当前正式发布包仅提供 **Windows x64** 构建；macOS / Linux 尚未提供官方构建
> （内部评估见仓库 `docs/research/3.14.1/cross_platform_assessment.md`，不属于发布支持范围）。

## 支持范围

SlimeFinder 当前是 **x64 Windows** 构建，基于 Qt 6.11：

| 系统 | 状态 |
|---|---|
| Windows 11 x64 | 支持 |
| Windows 10 1809（build 17763）及以上 x64 | 支持（Qt 6.11 官方最低版本） |
| Windows 10 低于 1809 | 不支持/不保证 |
| Windows 8.1 / 8 / 7 | 不支持（Qt 6 已移除 Win7/8/8.1 支持） |
| 32 位 Windows | 不支持 |
| Windows 11 ARM64 | 非官方（本包为 x64，依赖 x64 仿真） |
| Windows Server 2019/2022 | 未验证，不承诺 |

参考 Qt 官方支持矩阵：<https://doc.qt.io/qt-6.11/windows.html>

## 运行库与 GPU

- **VC++ 运行库**：3.14.1 起安装包自带 MSVC 2015–2022 x64 运行库。
  旧版本若在干净 Windows 10 上无法启动，需安装
  **Microsoft Visual C++ 2015–2022 Redistributable x64**。
- **显卡**：OpenCL 是可选的严格 GPU 后端；没有真实 GPU / 可用 OpenCL 驱动，或 GPU 自检失败时整次使用 CPU；自检通过后严格使用 GPU（运行期失败中止报错，不自动回退）。
- **CPU**：x64 + SSE2 即可；AVX2 存在时自动启用，不存在则走 SSE2。
- **显示**：Qt 6 使用 Windows 10 的 DPI/图形 API；建议保持 Windows Update 与显卡驱动更新。

## 兼容性建议

- 推荐 **Windows 10 21H2/22H2 x64** 或 **Windows 11 x64**；
- Win7/8.1 不受支持，若必须支持需要单独维护 Qt5 构建；
- 遇到启动失败，先确认系统为 Win10 1809+ x64，再检查 VC++ 运行库/杀毒软件拦截。

## 从 v3.13.18 升级

- `config.json` 可直接沿用（新设置取默认值；旧密度算法 `algorithm` 块等已删除键会在首次保存时自动清理）；
- **环形内/外半径自 v3.14.1 起固定**（Java 固定 24/128；Bedrock 由模拟距离决定），旧
  `settings.ringInner/ringOuter` 自定义值不再生效；
- 缓存格式与 v3.13.18 完全兼容，升级无需重扫/重建；
- GPU 默认仍关闭；勾选后启动时自动检测；旧的「启动时自动检测」开关已删除；
- 程序内「检查更新」升级（`/UPDATE=1`）会保留 config 与缓存；手动下载 Setup 覆盖安装会把旧配置
  改名为 `config.json.legacy` 并重置为默认设置，请优先使用程序内更新入口；
- 完整结论见仓库
  [upgrade_compat.md](https://github.com/PillerBean/SlimeFinder/blob/main/docs/research/3.15.5/upgrade_compat.md)
  （升级）与
  [install_readiness.md](https://github.com/PillerBean/SlimeFinder/blob/main/docs/research/3.15.5/install_readiness.md)
  （安装/卸载矩阵）。
