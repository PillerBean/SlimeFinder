# SlimeFinder 史萊姆區塊查詢器

[![release](https://img.shields.io/github/v/release/PillerBean/SlimeFinder?include_prereleases&label=release&color=blue)](https://github.com/PillerBean/SlimeFinder/releases)
[![downloads](https://img.shields.io/github/downloads/PillerBean/SlimeFinder/total?label=downloads)](https://github.com/PillerBean/SlimeFinder/releases)
[![license](https://img.shields.io/github/license/PillerBean/SlimeFinder?label=license)](LICENSE)
[![platform](https://img.shields.io/badge/platform-Windows%2010%2F11%20x64-informational)](https://github.com/PillerBean/SlimeFinder/releases)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C)](https://github.com/PillerBean/SlimeFinder)
[![OpenCL](https://img.shields.io/badge/GPU-OpenCL-2F7D32)](https://github.com/PillerBean/SlimeFinder/wiki/GPU-Performance)

> 🌐 **語言：** [简体中文](README.md) · **繁體中文** · [English](README.en.md)
>
> 🤖 本頁為簡體中文 README 的 **AI 翻譯**，翻譯品質問題歡迎透過
> [Issues](https://github.com/PillerBean/SlimeFinder/issues) 回饋。

**從「這個種子哪裡刷史萊姆」到「農場怎麼擺、掛機點在哪、多人怎麼聯合」——  
SlimeFinder 用一個原生程式覆蓋幾乎所有史萊姆區塊相關需求。**

Minecraft **Java / 基岩版**史萊姆區塊查詢與農場規劃工具，原生 **C++20 + Qt 6**，
支援 **GPU 加速、超大範圍搜尋、圖案匹配、單人/多人農場規劃、三維群系與版本化基岩版刷怪機制**。  
判定結果與已驗證的參考實作逐位一致。

自 **v3.18.0.0** 起預設使用全新的 QML 介面；v3.18.1.0 起支援簡體中文 / 繁體中文 / English；介面使用系統 UI 字型，不再內建額外中文字型。經典介面仍可透過 `SlimeFinder.exe --classic` 回溯。

[下載](#下載) · **[📦 版本索引](https://github.com/PillerBean/SlimeFinder/wiki/Version-Index)** · [Wiki](https://github.com/PillerBean/SlimeFinder/wiki) · [功能](#功能) · [常見問題](#常見問題) · [問題回饋](https://github.com/PillerBean/SlimeFinder/issues)

![SlimeFinder 介面](docs/images/screenshot.png)

## 效能定位與優化思路來源

**定位：相容最廣前提下的最強跨廠商查找器。**

- 同一套安裝包涵蓋 Windows 10/11 x64 上的 **AMD / Intel / NVIDIA OpenCL** 與 **CPU 回退**；
- 不依賴 CUDA；GPU/CPU 判定結果逐位一致；
- NVIDIA 專用 CUDA 工具在部分全圖原始掃描基準上仍可能更快；本專案優先保證跨廠商可用性，並持續縮小演算法與吞吐差距；
- AMD / Intel / 內顯 / 無獨顯使用者，都能使用完整的 GPU/CPU 路徑。

### 已實裝/研發中的第三方優化思路

以下只借鑑公開的**優化思路**，由本專案獨立實作，**不複製原始碼**。逐項來源、commit、檔案與授權狀態見
[community_optimization_sources.md](docs/research/3.16.1/community_optimization_sources.md)。

- **Java 稀有拒絕取樣分離（rare rejection）**：優化思路來自 li_zi_O_o 的 SlimeFinder：
  <https://github.com/OvOliziOvO/slime>（commit `5dda64d`，演算法說明 §1、`SlimeCpuBitmap.h`、`SlimeCoreGPU.cu`；無頂層 LICENSE，README 要求署名）。**已實裝（含 rare-hit 座標求解）**。
- **X/Z 相位復用**：優化思路來自 li_zi_O_o 的 SlimeFinder（來源同上）。**打包字掃描原語與 H1 相位生產分派均已實裝。AMD 裝置預設自動啟用（覆蓋效率不足自動回退）；NVIDIA/Intel 需 `SLIME_RING_H1_PHASE=1`，`=0` 可強制關閉。AMD 全圖 1.74–1.76×、種子 hash 不變；字掃描 3.0–6.9×**。
- **CPU SAT + 20 段 donut runs 精確計數**：優化思路來自 CITYWIDESIGN 的 SlimeRadar：
  <https://github.com/CITYWIDESIGN/SlimeRadar>（commit `4fbd8aa`，`src/cpu_search.c`、`src/slime.h`；無 LICENSE，未複製程式碼）。**已評估：語意不匹配，不採用**。
- **CUDA Tensor Core MMA / f16x2 / cp.async**：僅作為效能對照研究，**不進入**本專案的跨廠商 OpenCL 路徑。

## 為什麼選擇 SlimeFinder

- **🧭 一個程式覆蓋絕大多數需求**  
  查區塊、查密度、匹配圖案、規劃單人農場、最佳化多人農場、看地圖、複製傳送指令——
  大多數情況不需要再開多個工具來回對照。
- **⚡ 極致效能**  
  C++20 原生實作，AVX2 批次判定、OpenMP 多執行緒、分塊搜尋、歷史快取重用、
  預篩與 K3 上界剪枝；大範圍搜尋也不會把記憶體吃滿。
- **🎮 GPU 廣相容 + 大範圍環形成績加速**
  OpenCL 加速支援 AMD / NVIDIA / Intel 顯示卡；真實 GPU 自檢通過後嚴格使用 GPU（可能更慢也不回退），只有自檢失敗才整次使用 CPU。
  GPU 加速效果取決於範圍、模式、顯存與驅動，沒有通用倍數。v3.18.1 本機實測（Ryzen 5 5600 + RX 6750 GRE 10GB）：
  嚴格圖案 4096² Java CPU 5.7 ms → GPU 4.7 ms（約 1.2×），Bedrock CPU 47.4 ms → GPU 11.5 ms（約 4.1×）；
  16384² Java CPU 59.1 ms → GPU 42.2 ms（約 1.4×）。環形/全圖資料見 Wiki《GPU 與效能》。
- **🗺️ 結果不只是座標**  
  地圖預覽、環帶覆蓋、建議掛機高度、距離/覆蓋率/折算面積排序，
  以及一鍵 `/tp` 傳送指令，直接拿去用。
- **🧱 Java 與基岩版分開處理**  
  兩個平台各自維護判定、群系、農場與版本差異，不把一版的機制硬套到另一版。
- **🛡️ 結果可驗證**  
  嚴格路徑與獨立參考實作對拍；自檢涵蓋 GUI、核心、K3、參考掃描與安裝包內容。

## 基岩版機制更新（v3.16）

- **版本化多層農場**：1.18+「棋盤多層式」16 層（平台 -64..-4，每層平台上方 1 格按世界座標 (x+z) 偶棋盤鋪單格地獄門，最高門 -3≤Y0）；1.18 前保留舊版 10 層；
- **最佳掛機點**：固定農場形狀下枚舉 AFK 點，計算 24 格禁刷球、128 格刷怪球殼與模擬區塊 mask 的交集；
- **逐層三維群系**：蘑菇島/深暗/河流等不可刷層排除，`frozen_river` 按正式版資料保留；
- **硫黃洞穴競爭**：正式版 26.30+ 按史萊姆/硫方怪權重折算（P=0.4）；
- **平均效率排序**：不再用單層最佳高度或固定 Y，改為所有層平均效率。
- **環形掃描三檔**：撒點抽取 / 環帶上界複核 / 窮舉精確（相位加速檔已移除）。
- **自動密度（預設）**：依目標數量回傳最優 N 個，完整預篩優先保證品質；結果依密度排序，最低密度框僅在進階設定中顯示。

## 功能

### 查詢與驗證

- **Java / 基岩版**史萊姆區塊逐位判定，嚴格路徑與參考實作對拍；
- **圖案搜尋**：2×2、邊框、單格、自訂圖案，支援旋轉匹配；
- **密度搜尋**：閾值匹配、最佳 N 個、提前停止、智慧範圍、分層/取樣；
- **超大範圍**：Java 世界邊界級範圍，基岩版按精度上限分塊搜尋；
- **結果校驗**：覆蓋率、區塊數、加權面積、參考掃描交叉驗證。

### 農場規劃

- **單人農場**：環形覆蓋規劃，輸出建議掛機點、有效面積與傳送座標；
- **多人農場**：多傳送門聯合最佳化，完整覆蓋、最少假人、時間預算；
- **基岩版農場**：棋盤多層式、多層平均效率、掛機點按最終效率重算、模擬區塊限制、三維群系與硫黃洞穴競爭；
- **Java 世界生成類型**：`預設 / 巨大化`（群系佈局相同，巨大化只改地形高度）、`群系巨大化`（Large Biomes）、`單一群系`（1.13+，先選版本再選 Overworld 群系；權重 0 會警告）；全域作用於地圖、加權搜尋、AFK 與多傳送門農場，投影僅寫入 Description。
- **高度推薦**：Java 按實際農場層取樣 3D 群系，基岩版按版本化 Y 範圍計算。

### 地圖、快取與體驗

- 地圖預覽、群系上色、環帶/結果覆蓋層；
- 歷史判定快取重用，大範圍重複搜尋更快；
- 頂欄本程式 CPU/GPU 與系統 RAM 即時佔用；
- 簡體中文 / 繁體中文 / English；
- 可選匿名統計（預設關閉）。

## 下載

| 管道 | 說明 |
|---|---|
| **正式版（Latest）** | <https://github.com/PillerBean/SlimeFinder/releases/latest> |
| **測試版 / 歷史版本** | <https://github.com/PillerBean/SlimeFinder/releases>（帶 `Pre-release` 標記的是測試版；歷史版本為二進位封存） |

- 本測試版更新說明：[docs/release_notes/v3.19.1.0.md](docs/release_notes/v3.19.1.0.md)；
- 目前正式版更新說明：[docs/release_notes/v3.19.0.0.md](docs/release_notes/v3.19.0.0.md)（Latest 正式版）；
- 平台：Windows 10 1809+ / 11 x64；
- **僅提供安裝包** `SlimeFinder-*-Setup.exe`（預設安裝到 Program Files，需管理員權限）；免安裝 zip 已停止發佈，舊 zip 見歷史 Release；
- 更新方式：自 v3.12.3 起僅提示新版本，不再自動下載或安裝；請手動下載 Setup 並核對 SHA256；
- 目前正式版：**v3.19.0.0**（Latest；嚴格 GPU/CPU 單後端正式版）；最新測試版：**v3.19.1.0**（Pre-release；Java 26.4 / 26.4.1 合併 + 冰洞測試版）。**v3.18.0.0 / v3.18.1.0 / v3.18.1.1 的正式資格均已撤回；v3.12.3 / v3.14.0 也已撤回正式版資格**；全部版本以 Releases 頁面為準。
- 目前原始碼建置：**v3.19.1.0**（Pre-release 測試版，已發佈至 Releases）。
- 發布規則：**任何發包 / Release 上傳都必須由使用者明確批准，測試包和熱修也不例外**；本機構建不算發包。詳見 [AGENTS.md](AGENTS.md)。

## 快速開始

1. 從 Releases 取得 `SlimeFinder-*-Setup.exe`，依精靈安裝（需管理員權限）；
2. 從開始功能表/桌面執行 `SlimeFinder.exe`；
3. 選擇 Java/基岩版、種子、搜尋範圍、圖案搜尋或農場搜尋（單人/多人），點「開始搜尋」；
4. GPU 加速為選項（設定 → 效能）。開啟後先做真實 GPU 自檢；自檢通過後搜尋嚴格走 GPU（可能比 CPU 慢），只有自檢失敗才整次使用 CPU。

## 系統需求

- Windows 10 1809+ / 11 x64；
- 無需單獨安裝 Qt/執行階段（發行包已包含所需執行階段）；
- GPU 加速需要可用的真實 GPU 與 OpenCL 驅動（AMD / NVIDIA / Intel 均可）；GPU 自檢失敗時整次使用 CPU；執行期 GPU 失敗會中止並報錯，不自動回退 CPU。

## 隱私與匿名統計

程式預設離線執行，**匿名統計預設關閉**。可在「說明 → 匿名統計（協助改進）」自願開啟；開啟後會傳送
版本、平台/硬體、遊戲平台、世界種子、搜尋設定、結果摘要/座標、耗時與速度等資訊，用於改進程式。
不傳送存檔路徑、日誌內容、帳號或持久 ID；伺服器端不保存 IP。完整說明見 [docs/privacy.md](docs/privacy.md)。

## 常見問題

- **防毒軟體誤報**：程式未做程式碼簽章，部分防毒軟體可能誤報；請從本倉庫 Releases 下載並核對
  `SHA256SUMS`，必要時加入白名單。
- **GPU 不生效 / 想強制用 GPU**：更新顯示卡驅動並重新「檢測一次」。勾選 GPU 後先做真實自檢；自檢通過後所有搜尋嚴格在 GPU 上執行（即使更慢也不回退），只有自檢失敗時整次使用 CPU；通過自檢後的執行期 GPU 失敗會中止報錯，不自動回退。若追求速度，可手動關閉 GPU。
- **檢查更新失敗**：自動模式會測速鏡像；仍失敗可點「開啟網盤下載頁（備用）」。
- **舊版本**：Releases 保留歷史二進位封存；舊版本原始碼未保留。

更多見 [Wiki / 常見問題](https://github.com/PillerBean/SlimeFinder/wiki) 或
[Issues](https://github.com/PillerBean/SlimeFinder/issues)。

## 已知限制

- **僅支援 Windows 10 1809+ / Windows 11 x64**；沒有 macOS / Linux 官方建置，32 位元 Windows 與 Windows 11 ARM64 非官方支援（本包為 x64）。
- **安裝包未做程式碼簽章**，SmartScreen 或部分防毒軟體可能提示/誤報；請只從本儲存庫 Releases 下載並核對 `SHA256SUMS`。
- **內部診斷文字為簡體中文**：日誌、錯誤詳情等診斷資訊依設計不隨介面語言切換（介面本身支援簡中/繁中/英文）。
- **解除安裝會刪除安裝目錄內容**：使用者設定、快取與日誌都在安裝目錄內，解除安裝前請備份需要保留的 `config.json` 或快取。
- **GPU 加速為選用嚴格後端**：沒有可用 OpenCL 驅動或 GPU 自檢失敗時整次使用 CPU；GPU 自檢通過後嚴格在 GPU 執行（可能比 CPU 慢）；執行期 GPU 失敗不自動回退。超大範圍搜尋仍需較長時間或依賴快取建置。

## 從原始碼建置

```bat
:: 需要 VS2022、CMake 3.20+、Qt 6.11 msvc2022_64
cmd /c scripts\build\build_repo.cmd
build\slime_tests.exe --unit
```

詳細步驟（封裝、安裝包、自檢）見 [docs/build_instructions.md](docs/build_instructions.md)。

## 版本與發佈規則

- 版本號以 `src/platform/windows/app.rc` 的 `APP_VERSION` 為唯一來源，採用四段式 `a.b.c.d`（目前正式版 `v3.19.0.0`；本原始碼建置為 `v3.19.1.0` 測試版）；詳見 [docs/versioning.md](docs/versioning.md)；
  發佈前執行 `scripts/release/verify_package_content.ps1` 校驗各版本字面量一致；
- **正式發佈**：Release 不勾 `Pre-release` ⇒ 成為 Latest（作為手動下載入口，不再自動更新）；
- **測試發佈**：勾選 `Pre-release` ⇒ 不會成為 Latest；
- Latest 由發佈者手動控制；完整流程見 [docs/GITHUB_PUBLISH_GUIDE.md](docs/GITHUB_PUBLISH_GUIDE.md)。

## 授權與來源

本專案**原始碼公開、非商業使用**：

- 授權條款：[PolyForm Noncommercial 1.0.0](LICENSE)（含 Required Notice 署名要求）
- 任何複製、再散佈或修改版必須保留著作權聲明與 Required Notice，並註明來源：
  **SlimeFinder — <https://github.com/PillerBean/SlimeFinder>**
- 商業使用（含付費產品或服務、商業營運）需作者另行書面授權
- 第三方元件：cubiomes（MIT）、OpenCL-Headers（Apache-2.0）、Qt 6（LGPLv3/GPLv3/商業授權，
  以發行包內 Qt 元件為準）；詳見 [NOTICE](NOTICE)

## 文件與 Wiki

- [Wiki（快速開始 / 功能 / GPU / 更新 / FAQ）](https://github.com/PillerBean/SlimeFinder/wiki)
- [版本索引（依版本號排序）](https://github.com/PillerBean/SlimeFinder/wiki/Version-Index)
- [版本號規則](docs/versioning.md)
- [使用者手冊](docs/user_manual.md)
- [建置與封裝](docs/build_instructions.md)
- [GitHub 發佈指南](docs/GITHUB_PUBLISH_GUIDE.md)
- [社群效能對照](docs/history/community_benchmark_reference.md)

## 鳴謝

- **B 站：离殇之枫** —— 補充 / 指導基岩版機制以及優化農場架構。

## 作者與回饋

- 作者：PillerBean
- B 站主頁：<https://space.bilibili.com/1413251461>
- 問題回饋 / 功能建議：<https://github.com/PillerBean/SlimeFinder/issues>
