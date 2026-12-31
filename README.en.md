# SlimeFinder — Minecraft Slime Chunk Finder

[![release](https://img.shields.io/github/v/release/PillerBean/SlimeFinder?include_prereleases&label=release&color=blue)](https://github.com/PillerBean/SlimeFinder/releases)
[![downloads](https://img.shields.io/github/downloads/PillerBean/SlimeFinder/total?label=downloads)](https://github.com/PillerBean/SlimeFinder/releases)
[![license](https://img.shields.io/github/license/PillerBean/SlimeFinder?label=license)](LICENSE)
[![platform](https://img.shields.io/badge/platform-Windows%2010%2F11%20x64-informational)](https://github.com/PillerBean/SlimeFinder/releases)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C)](https://github.com/PillerBean/SlimeFinder)
[![OpenCL](https://img.shields.io/badge/GPU-OpenCL-2F7D32)](https://github.com/PillerBean/SlimeFinder/wiki/GPU-Performance)

> 🌐 **Language:** [简体中文](README.md) · [繁體中文](README.zh-TW.md) · **English**
>
> 🤖 This page is an **AI translation** of the Simplified Chinese README. Feedback on translation
> quality is welcome via [Issues](https://github.com/PillerBean/SlimeFinder/issues).

**From "where do slimes spawn in this seed?" to "how should the farm be built, where should I AFK,
and how do multiple players combine" — SlimeFinder covers almost every slime-chunk need in one native app.**

A slime chunk finder and farm planner for Minecraft **Java / Bedrock Edition**, built natively with
**C++20 + Qt 6**: **optional GPU acceleration, very large searches, pattern matching, single/multi-farm
planning, 3D biomes, and versioned Bedrock spawning mechanics.**
Results match the verified reference implementation bit-for-bit.

Since **v3.18.0.0** the app uses the new QML interface by default; v3.18.1.0 adds Simplified Chinese / Traditional Chinese / English; the UI uses the system UI font and does not bundle an extra CJK font. The classic UI remains available via `SlimeFinder.exe --classic`.

[Download](#downloads) · **[📦 Version index](https://github.com/PillerBean/SlimeFinder/wiki/Version-Index)** · [Wiki](https://github.com/PillerBean/SlimeFinder/wiki) · [Features](#features) · [FAQ](#faq) · [Issue tracker](https://github.com/PillerBean/SlimeFinder/issues)

![SlimeFinder UI](docs/images/screenshot.png)

## Positioning and optimization-source attribution

**Positioning: the most compatible cross-vendor slime finder, and the strongest within that compatibility boundary.**

- One installer covers **AMD / Intel / NVIDIA OpenCL** and **CPU fallback** on Windows 10/11 x64;
- No CUDA dependency; GPU/CPU results match bit-for-bit;
- NVIDIA-specific CUDA tools may still be faster on some full-world raw-scan benchmarks; SlimeFinder prioritizes cross-vendor availability and keeps closing the algorithmic/throughput gap;
- AMD / Intel / integrated-GPU / CPU-only users get a complete usable path.

### Implemented or in-progress third-party ideas

Only public **optimization ideas** are referenced; implementations are independent and **no source code is copied**. Per-item sources, commits, files, and license status:
[community_optimization_sources.md](docs/research/3.16.1/community_optimization_sources.md).

- **Java rare-rejection separation**: idea from li_zi_O_o's SlimeFinder:
  <https://github.com/OvOliziOvO/slime> (commit `5dda64d`, optimization notes §1, `SlimeCpuBitmap.h`, `SlimeCoreGPU.cu`; no top-level LICENSE, README requires attribution). **Implemented (including rare-hit coordinate solving)**.
- **X/Z phase reuse**: idea from the same SlimeFinder repository. **Packed-word scan primitive and H1 phase production dispatch implemented. Auto-enabled by default on AMD (low-coverage falls back); NVIDIA/Intel require `SLIME_RING_H1_PHASE=1`, `=0` forces off. AMD full-map 1.74–1.76× with unchanged seed hash; packed-word 3.0–6.9×**.
- **CPU SAT + 20-run donut exact counting**: idea from CITYWIDESIGN's SlimeRadar:
  <https://github.com/CITYWIDESIGN/SlimeRadar> (commit `4fbd8aa`, `src/cpu_search.c`, `src/slime.h`; no LICENSE, no code copied). **Evaluated: semantics mismatch, not adopted**.
- **CUDA Tensor Core MMA / f16x2 / cp.async**: studied only as a performance reference; not used in the cross-vendor OpenCL path.

## Why SlimeFinder

- **🧭 One app for almost every slime-chunk need**  
  Find chunks, measure density, match patterns, plan a single farm, optimize multi-farm portals,
  inspect the map, and copy teleport commands — one tool instead of several.
- **⚡ Engineered for speed**  
  Native C++20, AVX2 batch checks, OpenMP, chunked search, reusable caches, prescan and K3 pruning;
  large searches stay within a bounded memory budget.
- **🎮 Broad GPU support + fast large-ring search**
  OpenCL acceleration on AMD / NVIDIA / Intel GPUs; once a real GPU self-check passes, compute stays on GPU strictly (even if slower), and only a failed self-check makes the whole run use CPU.
  GPU speedup depends on range, mode, VRAM and driver; there is no universal multiplier. Measured on v3.18.1 with a Ryzen 5 5600 + RX 6750 GRE 10GB:
  strict pattern 4096² Java CPU 5.7 ms → GPU 4.7 ms (≈1.2×), Bedrock CPU 47.4 ms → GPU 11.5 ms (≈4.1×);
  16384² Java CPU 59.1 ms → GPU 42.2 ms (≈1.4×). See the GPU Performance wiki page for ring/full-map data.
- **🗺️ More than coordinates**  
  Map preview, ring coverage, recommended AFK height, distance/coverage/area ranking, and one-click `/tp`.
- **🧱 Java and Bedrock handled separately**  
  Each platform keeps its own detection, biomes, farm rules, and version differences.
- **🛡️ Verifiable results**  
  Strict paths are cross-checked against independent references; self-tests cover GUI, kernel, K3,
  reference scans, and package contents.

## Bedrock mechanics update (v3.16)

- **Versioned layered farms**: 1.18+ “Checker Layered” 16 floors (-64..-4; single-block portals at floor+1 on world (x+z) even, highest portal -3≤Y0); pre-1.18 keeps the legacy 10-layer model;
- **Best AFK point**: enumerate AFK points for a fixed farm footprint, intersect the 24-block no-spawn
  sphere, 128-block spawn shell, and simulated-chunk mask;
- **Per-layer 3D biomes**: exclude non-spawn layers (mushroom fields, deep dark, river, …), keep
  `frozen_river` per release data;
- **Sulfur-cave competition**: formal 26.30+ uses slime/sulfur-cube weights (P=0.4);
- **Average-efficiency ranking**: no single best-height/fixed-Y; rank by the mean over all layers.

## Features

### Search and verification

- Java / Bedrock slime-chunk checks, strict paths verified against reference implementations;
- **Pattern search**: 2×2, border, single cell, custom patterns with rotation matching;
- **Density search**: threshold, best N, early stop, smart range, layered/sampled modes;
- **Very large ranges**: Java world-border scale; Bedrock chunked searching;
- **Result validation**: coverage, chunk count, weighted area, reference scan cross-checks.

### Farm planning

- **Single farm**: ring coverage planning with recommended AFK point, effective area and teleport coordinates;
- **Multi farm**: joint portal optimization with full coverage, minimum bots and time budget;
- **Bedrock farm**: Checker Layered architecture, layer-average efficiency, AFK point recomputed from final efficiency, simulated-chunk limits, 3D biomes, sulfur-cave competition;
- **Java world generation types**: Default / Amplified (same biome layout; Amplified only changes terrain height), Large Biomes, and Single Biome (1.13+; choose the version first, then an Overworld biome; zero-weight biomes show a warning). Applies to the map, weighted search, AFK and multi-farm; projections record it in Description only.
- **Height recommendation**: Java samples 3D biomes at the actual farm layer; Bedrock uses versioned Y ranges.
- **Three ring-scan tiers**: random sampling / annulus upper-bound check / exhaustive (phase acceleration removed).
- **Auto density (default)**: returns the best N by target count with full-prescan quality first; results are density-sorted and the threshold field appears only in Advanced settings.

### Map, cache and UX

- Map preview, biome coloring, ring/result overlays;
- Reusable historical caches for repeated large searches;
- This app's CPU/GPU and system RAM monitor in the top bar;
- Simplified Chinese / Traditional Chinese / English;
- Optional anonymous telemetry (off by default).

## Downloads

| Channel | Notes |
|---|---|
| **Stable (Latest)** | <https://github.com/PillerBean/SlimeFinder/releases/latest> |
| **Test / historical versions** | <https://github.com/PillerBean/SlimeFinder/releases> (`Pre-release` marks a test build; historical versions are binary archives) |

- This test release notes: [docs/release_notes/v3.19.1.0.md](docs/release_notes/v3.19.1.0.md);
- Current stable release notes: [docs/release_notes/v3.19.0.0.md](docs/release_notes/v3.19.0.0.md) (Latest);
- Platform: Windows 10 1809+ / 11 x64;
- **Installer only**: `SlimeFinder-*-Setup.exe` (installs to Program Files by default; administrator permission required). Portable zip is discontinued; old zips remain in historical Releases;
- Updates: since v3.12.3 the app only notifies about new versions — no automatic download or installation. Download the Setup manually and verify SHA256;
- Current stable: **v3.19.0.0** (Latest; strict GPU/CPU single-backend release); latest test: **v3.19.1.0** (Pre-release; Java 26.4 / 26.4.1 grouped + Ice Caves test build). **v3.18.0.0 / v3.18.1.0 / v3.18.1.1 had their stable status withdrawn; stable status of v3.12.3 / v3.14.0 was also withdrawn**; always use Releases as the source of truth.
- Current source build: **v3.19.1.0** (Pre-release test build, published to Releases).
- Release policy: **any package upload / GitHub Release requires explicit user approval, including test builds and hotfixes**; local builds do not count as publishing. See [AGENTS.md](AGENTS.md).

## Quick start

1. Get `SlimeFinder-*-Setup.exe` from Releases and follow the installer (administrator permission required);
2. Launch `SlimeFinder.exe` from the Start menu or desktop;
3. Choose Java/Bedrock, the world seed, search range, and pattern or farm search (single/multi), then click **Start search**;
4. GPU acceleration is optional (Settings → Performance). Enabling it runs a real GPU self-check; once it passes, searches use GPU strictly (may be slower than CPU), and only a failed self-check makes the whole run use CPU.

## System requirements

- Windows 10 1809+ / 11 x64;
- No separate Qt/runtime installation needed (the release package bundles required runtimes);
- GPU acceleration requires a real GPU and a working OpenCL driver (AMD / NVIDIA / Intel). A failed GPU self-check makes the whole run use CPU; a runtime GPU failure stops with an error instead of falling back to CPU.

## Privacy & anonymous telemetry

The program runs offline by default and **anonymous telemetry is off by default**. You can opt in via
Help → Anonymous telemetry (help improve). When enabled it sends version, platform/hardware, game edition,
world seed, search settings, result summary/coordinates, and timing/speed data to improve the program.
It never sends save paths, log contents, accounts, or persistent IDs; the server does not store IP addresses.
See [docs/privacy.md](docs/privacy.md) for details.

## FAQ

- **Antivirus false positive**: the binary is not code-signed; some antivirus products may flag it.
  Download only from this repository's Releases and verify `SHA256SUMS`; add an exclusion if needed.
- **GPU does not help / force GPU**: update your GPU driver and click "Detect once" again. After enabling GPU a real self-check runs; once it passes, every search runs strictly on GPU (even if slower) and only a failed self-check makes the whole run use CPU. A runtime GPU failure after a passing self-check stops with an error instead of falling back. Disable GPU manually if you prefer speed.
- **Update check fails**: automatic mode tries speed-tested mirrors; if it still fails, use
  "Open the cloud download page (fallback)".
- **Old versions**: Releases keeps historical binary archives; source code for old versions is not kept.

More in the [Wiki / FAQ](https://github.com/PillerBean/SlimeFinder/wiki) or [Issues](https://github.com/PillerBean/SlimeFinder/issues).

## Known limitations

- **Windows 10 1809+ / Windows 11 x64 only**; no official macOS/Linux build, and 32-bit Windows / Windows 11 ARM64 are not officially supported (this package is x64).
- **The installer is not code-signed**; SmartScreen or some antivirus tools may warn or misreport it. Download only from this repository's Releases and verify `SHA256SUMS`.
- **Internal diagnostics are Simplified Chinese by design**: logs and detailed error information do not follow the UI language (the UI itself supports Simplified/Traditional Chinese and English).
- **Uninstalling removes the install directory contents**: user config, cache and logs live there; back up any `config.json` or cache you need before uninstalling.
- **GPU acceleration is an optional strict backend**: without a working OpenCL driver or when GPU self-check fails, the whole run uses CPU; when GPU self-check passes, compute stays on GPU even if slower; runtime GPU failures do not fall back silently. Very large searches may still take a long time or need a built cache.

## Building from source

```bat
:: Requires VS2022, CMake 3.20+, Qt 6.11 msvc2022_64
cmd /c scripts\build\build_repo.cmd
build\slime_tests.exe --unit
```

For details (packaging, installer, self-test), see [docs/build_instructions.md](docs/build_instructions.md).

## Versioning & release rules

- The version comes from `APP_VERSION` in `src/platform/windows/app.rc` and uses four segments `a.b.c.d` (current stable `v3.19.0.0`; this source tree builds test version `v3.19.1.0`); see [docs/versioning.md](docs/versioning.md);
  run `scripts/release/verify_package_content.ps1` before a release to verify every version literal matches;
- **Stable release**: don't tick `Pre-release` ⇒ becomes Latest (manual download entry; no auto-update);
- **Test release**: tick `Pre-release` ⇒ never becomes Latest;
- Latest is controlled manually by the maintainer; full process in [docs/GITHUB_PUBLISH_GUIDE.md](docs/GITHUB_PUBLISH_GUIDE.md).

## License & credits

This project is **source-available for non-commercial use**:

- License: [PolyForm Noncommercial 1.0.0](LICENSE) (with Required Notice attribution requirements)
- Any copy, redistribution, or modified version must keep the copyright notice and Required Notice, and
  attribute the source: **SlimeFinder — <https://github.com/PillerBean/SlimeFinder>**
- Commercial use (including paid products/services or commercial operation) requires separate written
  permission from the author
- Third-party components: cubiomes (MIT), OpenCL-Headers (Apache-2.0), Qt 6 (LGPLv3/GPLv3/commercial;
  whichever Qt components are bundled in the release package); see [NOTICE](NOTICE)

## Documentation & Wiki

- [Wiki (quick start / features / GPU / updates / FAQ)](https://github.com/PillerBean/SlimeFinder/wiki)
- [Version index (sorted by version)](https://github.com/PillerBean/SlimeFinder/wiki/Version-Index)
- [Versioning rules](docs/versioning.md)
- [User manual](docs/user_manual.md)
- [Build & packaging](docs/build_instructions.md)
- [GitHub publishing guide](docs/GITHUB_PUBLISH_GUIDE.md)
- [Community performance reference](docs/history/community_benchmark_reference.md)

## Acknowledgements

- **Bilibili: 离殇之枫** — contributed and guided Bedrock Edition mechanics and optimized the farm architecture.

## Author & feedback

- Author: PillerBean
- Bilibili: <https://space.bilibili.com/1413251461>
- Issues / feature requests: <https://github.com/PillerBean/SlimeFinder/issues>
