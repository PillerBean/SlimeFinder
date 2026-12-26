# SlimeFinder 史莱姆区块查找器

Minecraft Java / 基岩版**史莱姆区块查找工具**，原生 **C++20 + Qt 6**，支持 GPU 加速与超大范围搜索；
判定结果与已验证的参考实现逐位一致。

> ## 📦 按版本查找 / 下载
> **[→ 打开版本索引（按版本号排序）](Version-Index)**
> GitHub 的 Releases 页面固定按**发布时间**排序，补传历史版本后顺序会乱；
> 找旧版本请用上面的版本索引。

![SlimeFinder 界面](https://raw.githubusercontent.com/PillerBean/SlimeFinder/main/docs/images/screenshot.png)

## 这是什么

- 输入种子和范围，快速找出史莱姆区块（密度、图案、环形覆盖）
- 支持 Java 版与基岩版；Java 可搜到世界边界；基岩搜索缩至 ±131,072 区块（float32 0.25 精度边界）
- GPU（OpenCL）严格单后端：真实 GPU 自检通过后搜索严格在 GPU 执行，只有自检失败时才整次使用 CPU
- Windows 10/11 x64；**只提供 Setup 安装包**（更新需手动下载安装）

## 快速导航

| 页面 | 内容 |
|---|---|
| [快速开始](Getting-Started) | 下载、首次搜索、结果使用 |
| [功能说明](Features) | 密度/图案/环形/分层/采样/缓存 |
| [GPU 与性能](GPU-Performance) | 开启 GPU、实测数据、故障排查 |
| [性能定位与优化来源](Optimization-Sources) | 产品定位、第三方优化思路逐项来源与协议说明 |
| [系统兼容性](Compatibility) | Windows 10 1809+ / 11 x64 支持范围、运行库与 GPU 说明 |
| [更新与版本规则](Updates) | 手动更新、版本规则、GitHub/镜像/网盘来源 |
| [常见问题](FAQ) | 杀软误报、GPU 不生效、更新失败等 |

## 下载

所有版本都在 GitHub Releases 的 **Assets** 中：

- 稳定版（Latest）：<https://github.com/PillerBean/SlimeFinder/releases/latest>
- 测试版 / 历史版本：<https://github.com/PillerBean/SlimeFinder/releases>
  （带 `Pre-release` 标记的是测试版；历史版本为二进制归档）
- **当前正式版：v3.19.0.0** → [直接打开 Release](https://github.com/PillerBean/SlimeFinder/releases/tag/v3.19.0.0)
- **上一测试版：v3.18.4.0** → [直接打开 Release](https://github.com/PillerBean/SlimeFinder/releases/tag/v3.18.4.0)
- 本版默认使用全新 QML 界面；经典界面可用 `SlimeFinder.exe --classic` 回退。
- **v3.12.3 / v3.14.0 已撤回正式版资格**：缓存并发/保存缺陷，请升级并重新构建缓存。

每个版本的 Assets 里只需要下载：

1. `SlimeFinder-<版本>-Setup.exe`（安装包，默认安装到 Program Files，需要管理员权限）
2. `SHA256SUMS-<版本>.txt`（校验文件，可选用）

> 便携 zip 已停发；旧版本 zip 仍可从历史 Release 的 Assets 获取。
> 自 v3.12.3 起不再自动下载或自动安装：发现新版本后只提示，请手动下载 Setup 并核对 SHA256。

## 核心功能

- **密度模式**：阈值匹配、最优 N 个、提前停止、智能范围、分层/采样
- **图案模式**：2×2、边框、单格、自定义图案与旋转匹配
- **环形模式**：AFK 环形覆盖规划
- **GPU 加速**：真实 GPU 自检；自检通过后搜索严格使用 GPU（可能更慢也不回退），自检失败才整次使用 CPU
- **大范围搜索**：整图分块、有界内存、历史缓存复用
- **检查更新**：GitHub Releases 官方；官方不可达时自动测速镜像；蓝奏云网盘手动备用

## 相关链接

- 源码与 Releases：<https://github.com/PillerBean/SlimeFinder>
- 更新历史：<https://github.com/PillerBean/SlimeFinder/wiki/Version-Index>
- 构建说明：<https://github.com/PillerBean/SlimeFinder/blob/main/docs/build_instructions.md>
- 问题反馈：<https://github.com/PillerBean/SlimeFinder/issues>
- 作者 B 站：<https://space.bilibili.com/1413251461>

## 许可

源码公开、**非商业使用**：[PolyForm Noncommercial 1.0.0](https://github.com/PillerBean/SlimeFinder/blob/main/LICENSE)；
再分发/修改版必须保留版权与 Required Notice 并注明来源。商业使用需作者书面授权。
