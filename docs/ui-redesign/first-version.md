# QML UI 第一版验收记录（v3.18.0.0）

> 目标：可日常使用的完整第一版；后续仅做小改小修。  
> 旧 Widgets UI：保留，`SlimeFinder.exe --classic`。

## 核心功能

| 范围 | 状态 | 证据 |
|---|---|---|
| 图案搜索 | ✅ | 真实搜索 5 个结果、地图/结果同步 |
| 单人环形农场 | ✅ | 真实搜索 5 个覆盖率结果、Y 坐标 |
| 多人传送门农场 | ✅ | 实际跑通、地图覆盖层、模拟上界、文本报告 |
| 地图 | ✅ | 群系/史莱姆/结果框/传送门、滚轮缩放、拖动、双击重置 |
| 结果 | ✅ | 表格、覆盖率、复制 `/tp`、点击聚焦、多人报告 |
| 设置 | ✅ | 全部 AppSettings 字段（语言移植暂缓），真实读写 |
| 活动 | ✅ | 进度/反馈/日志/命令终端，CommandHost 执行 |
| 缓存下载 | ✅ | manifest 1024 包、勾选、并发下载、进度、入索引 |
| 缓存构建 | ✅ | 真实构建、分段写入、进度 |
| ZIP 导入 | ✅ | QML FileDialog + 严格导入 |
| 预扫描缓存 | ✅ | 列表、版本、大小、删除、清空、打开目录 |
| 帮助/GPU/关于 | ✅ | QML 弹层 |
| 主题 | ✅ | 浅/深色与地图同步 |
| 图标 | ✅ | 35 个自制 SVG，ink/white/muted 变体 |
| 默认启动 | ✅ | `SlimeFinder.exe` → QML；`--classic` → 旧 UI |
| 便携包 | ✅ | `scripts/release/package_qml_ui.ps1`，脱离 Qt PATH 运行 |

## 构建 / 测试

```text
cmake configure                               PASS
SlimeFinder target                            PASS
SlimeFinderQml target                         PASS
slime_tests --unit                            PASS
便携包启动                                    PASS
默认启动器 → QML                              PASS
真实搜索 / 多人农场 / 缓存清单                PASS
1280×860                                      PASS
1000×650                                      PASS（截图核对）
```

## 后续小改（不阻塞第一版）

- 检查更新 QML 弹层（当前旧 Widgets 对话框）；
- 联系 / 鸣谢 / 匿名统计入口改为 QML；
- 多语言移植；
- 少量动画与紧凑布局打磨；
- 官方安装包与 GitHub Release 流程切换。
