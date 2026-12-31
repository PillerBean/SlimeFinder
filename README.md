# SlimeFinder 史莱姆区块查找器

[![release](https://img.shields.io/github/v/release/PillerBean/SlimeFinder?include_prereleases&label=release&color=blue)](https://github.com/PillerBean/SlimeFinder/releases)
[![downloads](https://img.shields.io/github/downloads/PillerBean/SlimeFinder/total?label=downloads)](https://github.com/PillerBean/SlimeFinder/releases)
[![license](https://img.shields.io/github/license/PillerBean/SlimeFinder?label=license)](LICENSE)
[![platform](https://img.shields.io/badge/platform-Windows%2010%2F11%20x64-informational)](https://github.com/PillerBean/SlimeFinder/releases)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C)](https://github.com/PillerBean/SlimeFinder)
[![OpenCL](https://img.shields.io/badge/GPU-OpenCL-2F7D32)](https://github.com/PillerBean/SlimeFinder/wiki/GPU-Performance)

> 🌐 **语言 / Language：** **简体中文** · [繁體中文](README.zh-TW.md) · [English](README.en.md)
>
> 🤖 翻译说明：繁體中文与 English 页面为 **AI 翻译**（简体中文为原文），翻译问题欢迎
> [反馈](https://github.com/PillerBean/SlimeFinder/issues)。

**从「这个种子哪里刷史莱姆」到「农场怎么摆、挂机点在哪、多人怎么联合」——  
SlimeFinder 用一个原生程序覆盖几乎所有史莱姆区块相关需求。**

Minecraft **Java / 基岩版**史莱姆区块查找与农场规划工具，原生 **C++20 + Qt 6**，
支持 **GPU 加速、超大范围搜索、图案匹配、单人/多人农场规划、三维群系与版本化基岩版刷怪机制**。  
判定结果与已验证的参考实现逐位一致。

自 **v3.18.0.0** 起默认使用全新的 QML 界面；v3.18.1.0 起支持简体中文 / 繁體中文 / English；界面使用系统 UI 字体，不再内置额外中文字体。经典界面仍可通过 `SlimeFinder.exe --classic` 回退。

[下载](#下载) · **[📦 版本索引](https://github.com/PillerBean/SlimeFinder/wiki/Version-Index)** · [Wiki](https://github.com/PillerBean/SlimeFinder/wiki) · [功能](#功能) · [常见问题](#常见问题) · [问题反馈](https://github.com/PillerBean/SlimeFinder/issues)

![SlimeFinder 界面](docs/images/screenshot.png)

## 性能定位与优化思路来源

**定位：兼容最广前提下的最强跨厂商查找器。**

- 同一套安装包覆盖 Windows 10/11 x64 上的 **AMD / Intel / NVIDIA OpenCL** 与 **CPU 回退**；
- 不依赖 CUDA；GPU/CPU 判定结果逐位一致；
- NVIDIA 专用 CUDA 工具在部分全图原始扫描基准上仍可能更快；本项目优先保证跨厂商可用性，并持续缩小算法与吞吐差距；
- 对 AMD / Intel / 核显 / 无独显用户，提供完整可用的 GPU/CPU 路径。

### 已实装/在研的第三方优化思路

以下只借鉴公开的**优化思路**，由本项目独立实现，**不复制源代码**。逐项来源、commit、文件和许可证状态见
[community_optimization_sources.md](docs/research/3.16.1/community_optimization_sources.md)。

- **Java 稀有拒绝采样分离（rare rejection）**：优化思路来自于 li_zi_O_o 的 SlimeFinder：
  <https://github.com/OvOliziOvO/slime>（commit `5dda64d`，算法说明 §1、`SlimeCpuBitmap.h`、`SlimeCoreGPU.cu`；无顶层 LICENSE，README 要求署名）。**已实装（含 rare-hit 坐标求解）**。
- **X/Z 相位复用**：优化思路来自 li_zi_O_o 的 SlimeFinder（来源同上）。**打包字扫描原语与 H1 相位生产分派均已实装。AMD 设备默认自动启用（覆盖效率不足自动回退）；NVIDIA/Intel 需 `SLIME_RING_H1_PHASE=1`，`=0` 可强制关闭。AMD 全图 1.74–1.76×、种子 hash 不变；字扫描 3.0–6.9×**。
- **CPU SAT + 20 段 donut runs 精确计数**：优化思路来自于 CITYWIDESIGN 的 SlimeRadar：
  <https://github.com/CITYWIDESIGN/SlimeRadar>（commit `4fbd8aa`，`src/cpu_search.c`、`src/slime.h`；无 LICENSE，未复制代码）。**已评估：语义不匹配，不采用**。
- **CUDA Tensor Core MMA / f16x2 / cp.async**：仅作为性能对照研究，**不进入**本项目跨厂商 OpenCL 路径。

## 为什么选择 SlimeFinder

- **🧭 一个程序覆盖绝大多数需求**  
  查区块、查密度、匹配图案、规划单人农场、优化多人农场、看地图、复制传送命令——
  大多数情况下不需要再开多个工具来回对照。
- **⚡ 极致性能**  
  C++20 原生实现，AVX2 批量判定、OpenMP 多线程、分块搜索、历史缓存复用、
  预筛与 K3 上界剪枝；大范围搜索也不会把内存吃满。
- **🎮 GPU 广兼容 + 大范围环形成绩加速**
  OpenCL 加速支持 AMD / NVIDIA / Intel 显卡；真实 GPU 自检通过后严格使用 GPU（可能更慢也不回退），只有自检失败才整次使用 CPU。
  GPU 加速效果取决于范围、模式、显存与驱动，不存在通用倍数。v3.18.1 本机实测（Ryzen 5 5600 + RX 6750 GRE 10GB）：
  严格图案 4096² Java CPU 5.7 ms → GPU 4.7 ms（约 1.2×），Bedrock CPU 47.4 ms → GPU 11.5 ms（约 4.1×）；
  16384² Java CPU 59.1 ms → GPU 42.2 ms（约 1.4×）。环形/全图数据见 Wiki《GPU 与性能》。
- **🗺️ 结果不只是坐标**  
  地图预览、环带覆盖、建议挂机高度、距离/覆盖率/折算面积排序，
  以及一键 `/tp` 传送命令，直接拿去用。
- **🧱 Java 与基岩版分开处理**  
  两个平台各自维护判定、群系、农场与版本差异，不把一版的机制硬套到另一版。
- **🛡️ 结果可验证**  
  严格路径与独立参考实现对拍；自检覆盖 GUI、内核、K3、参考扫描和安装包内容。

## 基岩版机制更新（v3.16）

- **版本化多层农场**：1.18+「棋盘多层式」16 层（平台 -64..-4，每层平台上方 1 格按世界坐标 (x+z) 偶棋盘铺单格地狱门，最高门 -3≤Y0）；1.18 前保留旧版 10 层；
- **最佳挂机点**：固定农场形状下枚举 AFK 点，计算 24 格禁刷球、128 格刷怪球壳与模拟区块 mask 的交集；
- **逐层三维群系**：蘑菇岛/深暗/河流等不可刷层排除，`frozen_river` 按正式版数据保留；
- **硫黄洞穴竞争**：正式版 26.30+ 按史莱姆/硫方怪权重折算（P=0.4）；
- **平均效率排序**：不再用单层最佳高度或固定 Y，改为所有层平均效率。

## 功能

### 查找与验证

- **Java / 基岩版**史莱姆区块逐位判定，严格路径与参考实现对拍；
- **图案搜索**：2×2、边框、单格、自定义图案，支持旋转匹配；
- **密度搜索**：阈值匹配、最优 N 个、提前停止、智能范围、分层/采样；
- **超大范围**：Java 世界边界级范围，基岩版按精度上限分块搜索；
- **结果校验**：覆盖率、区块数、加权面积、参考扫描交叉验证。

### 农场规划

- **单人农场**：环形覆盖规划，输出建议挂机点、有效面积与传送坐标；
- **多人农场**：多传送门联合优化，完整覆盖、最少假人、时间预算；
- **基岩版农场**：棋盘多层式、多层平均效率、挂机点按最终效率重算、模拟区块限制、三维群系与硫黄洞穴竞争；
- **Java 世界生成类型**：`默认 / 巨大化`（群系布局相同，巨大化只改地形高度）、`群系巨大化`（Large Biomes）、`单一群系`（1.13+，先选版本再选 Overworld 群系；权重 0 会警告）；全局作用于地图、加权搜索、AFK 与多传送门农场，投影仅写 Description。
- **高度推荐**：Java 按实际农场层采样 3D 群系，基岩版按版本化 Y 范围计算。
- **环形扫描三档**：撒点抽取 / 环带上界复核 / 穷举精确（相位加速档已移除）。
- **自动密度（默认）**：按目标数量返回最优 N 个，完整预筛优先保证质量；结果按密度排序，最低密度框仅在高级设置中显示。

### 地图、缓存与体验

- 地图预览、群系上色、环带/结果覆盖层；
- 历史判定缓存复用，大范围重复搜索更快；
- 顶栏本程序 CPU/GPU 与系统 RAM 实时占用；
- 简体中文 / 繁體中文 / English；
- 可选匿名统计（默认关闭）。

## 下载

| 渠道 | 说明 |
|---|---|
| **正式版（Latest）** | <https://github.com/PillerBean/SlimeFinder/releases/latest> |
| **测试版 / 历史版本** | <https://github.com/PillerBean/SlimeFinder/releases>（带 `Pre-release` 标记的是测试版；历史版本为二进制归档） |

- 本测试版更新说明：[docs/release_notes/v3.19.1.0.md](docs/release_notes/v3.19.1.0.md)；
- 当前正式版更新说明：[docs/release_notes/v3.19.0.0.md](docs/release_notes/v3.19.0.0.md)（Latest 正式版）；
- 平台：Windows 10 1809+ / 11 x64；
- **仅提供安装包** `SlimeFinder-*-Setup.exe`（默认安装到 Program Files，需管理员权限）；便携 zip 已停发，旧 zip 见历史 Release；
- 更新方式：自 v3.12.3 起仅提示新版本，不再自动下载或安装；请手动下载 Setup 并核对 SHA256；
- 当前正式版：**v3.19.0.0**（Latest；严格 GPU/CPU 单后端正式版）；最新测试版：**v3.19.1.0**（Pre-release；Java 26.4 / 26.4.1 合并 + 冰洞测试版）。**v3.18.0.0 / v3.18.1.0 / v3.18.1.1 的正式资格均已撤回；v3.12.3 / v3.14.0 也已撤回正式版资格**；全部版本以 Releases 页面为准。
- 当前源码构建：**v3.19.1.0**（Pre-release 测试版，已发布至 Releases）。
- 发布规则：**任何发包 / Release 上传都必须由用户明确批准，测试包和热修也不例外**；本地构建不算发包。详见 [AGENTS.md](AGENTS.md)。

## 快速开始

1. 从 Releases 获取 `SlimeFinder-*-Setup.exe`，按向导安装（需管理员权限）；
2. 从开始菜单/桌面运行 `SlimeFinder.exe`；
3. 选择 Java/基岩版、种子、搜索范围、图案搜索或农场搜索（单人/多人），点「开始搜索」；
4. GPU 加速是可选项（设置 → 性能）。开启后先做真实 GPU 自检；自检通过后搜索严格走 GPU（可能比 CPU 慢），只有自检失败才整次使用 CPU。

## 系统要求

- Windows 10 1809+ / 11 x64；
- 无需单独安装 Qt/运行库（发行包已包含所需运行时）；
- GPU 加速需要可用的真实 GPU 与 OpenCL 驱动（AMD / NVIDIA / Intel 均可）；GPU 自检失败时整次使用 CPU；运行期 GPU 失败会中止并报错，不自动回退 CPU。

## 隐私与匿名统计

程序默认离线运行，**匿名统计默认关闭**。可在「帮助 → 匿名统计（帮助改进）」自愿开启；开启后会发送版本、平台/硬件、游戏平台、世界种子、搜索设置、结果摘要/坐标、耗时与速度等信息，用于改进程序。不发送存档路径、日志内容、账号或持久 ID；服务端不保存 IP。完整说明见 [docs/privacy.md](docs/privacy.md)。

## 常见问题

- **杀毒软件报毒**：程序未做代码签名，部分杀软会误报；请从本仓库 Releases 下载并核对 `SHA256SUMS`，必要时加白名单。
- **GPU 不生效 / 想强制用 GPU**：更新显卡驱动并重新「检测一次」。勾选 GPU 后先做真实自检；自检通过后所有搜索严格在 GPU 上执行（即使更慢也不回退），只有自检失败时整次使用 CPU；通过自检后的运行期 GPU 失败会中止报错，不自动回退。若追求速度，可手动关闭 GPU。
- **检查更新失败**：自动模式会测速镜像；仍失败可点「打开网盘下载页（备用）」。
- **旧版本**：Releases 保留历史二进制归档；旧版本源码未保留。

更多见 [Wiki / 常见问题](https://github.com/PillerBean/SlimeFinder/wiki) 或 [Issues](https://github.com/PillerBean/SlimeFinder/issues)。

## 已知限制

- **仅支持 Windows 10 1809+ / Windows 11 x64**；没有 macOS / Linux 官方构建，32 位 Windows 与 Windows 11 ARM64 非官方支持（本包为 x64）。
- **安装包未做代码签名**，SmartScreen 或部分杀毒软件可能提示/误报；请只从本仓库 Releases 下载并核对 `SHA256SUMS`。
- **内部诊断文本为简体中文**：日志、错误详情等诊断信息按设计不随界面语言切换（界面本身支持简中/繁中/英文）。
- **卸载会删除安装目录内容**：用户配置、缓存与日志都在安装目录内，卸载前请备份需要保留的 `config.json` 或缓存。
- **GPU 加速是可选严格后端**：没有可用 OpenCL 驱动或 GPU 自检失败时整次使用 CPU；GPU 自检通过后严格在 GPU 执行（可能比 CPU 慢）；运行期 GPU 失败不自动回退。超大范围搜索仍需较长时间或依赖缓存构建。

## 从源码构建

```bat
:: 需要 VS2022、CMake 3.20+、Qt 6.11 msvc2022_64
cmd /c scripts\build\build_repo.cmd
build\slime_tests.exe --unit
```

详细步骤（打包、安装包、自检）见 [docs/build_instructions.md](docs/build_instructions.md)。

## 版本与发布规则

- 版本号以 `src/platform/windows/app.rc` 的 `APP_VERSION` 为唯一来源，采用四段式 `a.b.c.d`（当前正式版 `v3.19.0.0`；本源码构建为 `v3.19.1.0` 测试版）；具体规则见 [docs/versioning.md](docs/versioning.md)；
  发布前运行 `scripts/release/verify_package_content.ps1` 校验各版本字面量一致；
- **正式发布**：Release 不勾 `Pre-release` ⇒ 成为 Latest（作为手动下载入口，不再自动更新）；
- **测试发布**：勾选 `Pre-release` ⇒ 不会成为 Latest；
- Latest 由发布者手动控制；完整流程见 [docs/GITHUB_PUBLISH_GUIDE.md](docs/GITHUB_PUBLISH_GUIDE.md)。

## 许可与来源

本项目**源码公开、非商业使用**：

- 许可证：[PolyForm Noncommercial 1.0.0](LICENSE)（含 Required Notice 署名要求）
- 任何复制、再分发或修改版必须保留版权声明与 Required Notice，并注明来源：
  **SlimeFinder — <https://github.com/PillerBean/SlimeFinder>**
- 商业使用（含付费产品或服务、商业运营）需作者另行书面授权
- 第三方组件：cubiomes（MIT）、OpenCL-Headers（Apache-2.0）、Qt 6（LGPLv3/GPLv3/商业许可，
  以发行包内 Qt 组件为准）；详见 [NOTICE](NOTICE)

## 文档与 Wiki

- [Wiki（快速开始 / 功能 / GPU / 更新 / FAQ）](https://github.com/PillerBean/SlimeFinder/wiki)
- [版本索引（按版本号排序）](https://github.com/PillerBean/SlimeFinder/wiki/Version-Index)
- [版本号规则](docs/versioning.md)
- [用户手册](docs/user_manual.md)
- [构建与打包](docs/build_instructions.md)
- [GitHub 发布指南](docs/GITHUB_PUBLISH_GUIDE.md)
- [社区性能对照](docs/history/community_benchmark_reference.md)

## 鸣谢

- **B 站：离殇之枫** —— 补充 / 指导基岩版机制以及优化农场架构。

## 作者与反馈

- 作者：PillerBean
- B 站主页：<https://space.bilibili.com/1413251461>
- 问题反馈 / 功能建议：<https://github.com/PillerBean/SlimeFinder/issues>
