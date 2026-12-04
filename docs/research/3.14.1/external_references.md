# 外部 GitHub 项目引用检查（3.14.1）

检查范围：仓库源码、CMake、第三方目录、构建脚本、应用运行时代码、文档/benchmark。
结论：**没有未声明的、链接进主程序的第三方 GitHub 依赖**；运行时代码只访问本项目
`PillerBean/SlimeFinder` 的 GitHub API/raw/release；其他 GitHub 引用为 MIT/Apache/BSD
vendored 代码或文档中的研究/对比链接。

## 1. 直接编译/运行依赖（必须保留声明）

| 项目 | 用途 | 形式 | 许可证/声明 |
|---|---|---|---|
| [Cubitect/cubiomes](https://github.com/Cubitect/cubiomes) | Java 群系/结构生成 | `third_party/cubiomes` 源码 vendored | MIT，`third_party/cubiomes/LICENSE` |
| [FragrantResult186/cubiomes-bedrock](https://github.com/FragrantResult186/cubiomes-bedrock) | Bedrock 群系查询独立工具 | `third_party/cubiomes-bedrock` 源码 vendored | MIT，`third_party/cubiomes-bedrock/LICENSE` |
| [richgel999/miniz](https://github.com/richgel999/miniz) | ZIP 缓存包严格检查/解压 | `third_party/miniz` 源码 vendored | MIT/public domain，README 已注明 |
| [facebook/zstd](https://github.com/facebook/zstd) | 缓存 pack 压缩 | `third_party/zstd` 源码 vendored | BSD-3-Clause；`third_party/zstd/LICENSE` |
| Khronos OpenCL-Headers | OpenCL 1.2 动态加载 | `third_party/OpenCL-Headers` | Apache-2.0；NOTICE 已声明 |
| Qt 6 | GUI/运行时 | 预编译 Windows 二进制链接 Qt | LGPLv3/GPLv3/商业；NOTICE 已声明 |

本轮已把 miniz、zstd 补进 `NOTICE`（此前 NOTICE 只列了 cubiomes/cubiomes-bedrock/OpenCL/Qt）。

构建方式：无 git submodule，无 CMake `FetchContent`/`ExternalProject` 网络下载；
第三方源码均随仓库 vendored。

## 2. 运行时代码中的 GitHub 引用

只有本项目自身：

- `src/gui/dialogs/UpdateDialog.cpp`：
  - `api.github.com/repos/PillerBean/SlimeFinder/releases/latest`
  - `api.github.com/repos/PillerBean/SlimeFinder/releases?per_page=5`
  - `github.com/PillerBean/SlimeFinder/releases/latest`
- 隐私/版本索引链接：`github.com/PillerBean/SlimeFinder/...`

没有第三方 API、遥测或运行时下载地址。

## 3. 文档/研究中的其他 GitHub 引用（不参与构建）

- 研究对比工具：
  - [yiezias/BetterSlimeFarm](https://github.com/yiezias/BetterSlimeFarm)
  - [wifi504/find-slime-chunk](https://github.com/wifi504/find-slime-chunk)
  - [dunxuan/SlimeChunkCounter](https://github.com/dunxuan/SlimeChunkCounter)
- 上游说明/链接：
  - `Cubitect/cubiomes-viewer`（仅第三方 README 里的工具链接）
  - `toolbox4minecraft/amidst`（biome color table 注释）
  - protolambda / jocopa3（Bedrock 算法逆向工作的文档致谢，不是代码仓库依赖）
- `third_party/zstd` 内部 README/源码引用的 xxHash、FSE/HUF、vcpkg、Conan 等，
  属于 zstd 自身来源说明/构建文档，不是本项目额外依赖。

## 4. 建议

- 发布包继续携带 `NOTICE` 与第三方 LICENSE；
- 若后续引入新的 GitHub 依赖，必须先登记到 `NOTICE`/本文件并确认许可证兼容；
- 当前 PolyForm Noncommercial 项目与 MIT/BSD/Apache 组件兼容（保留版权/许可声明）；
  Qt 以 LGPL 动态链接方式分发，需遵守 Qt 的 LGPL 条款。
