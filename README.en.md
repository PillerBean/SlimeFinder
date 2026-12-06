# SlimeFinder — Minecraft Slime Chunk Finder

[![release](https://img.shields.io/github/v/release/PillerBean/SlimeFinder?include_prereleases&label=release&color=blue)](https://github.com/PillerBean/SlimeFinder/releases)
[![downloads](https://img.shields.io/github/downloads/PillerBean/SlimeFinder/total?label=downloads)](https://github.com/PillerBean/SlimeFinder/releases)
[![license](https://img.shields.io/github/license/PillerBean/SlimeFinder?label=license)](LICENSE)
[![platform](https://img.shields.io/badge/platform-Windows%2010%2F11%20x64-informational)](https://github.com/PillerBean/SlimeFinder/releases)

> 🌐 **Language:** [简体中文](README.md) · [繁體中文](README.zh-TW.md) · **English**
>
> 🤖 This page is an **AI translation** of the Simplified Chinese README. Feedback on translation
> quality is welcome via [Issues](https://github.com/PillerBean/SlimeFinder/issues).

A slime chunk finder for Minecraft **Java / Bedrock Edition**, built natively with **C++20 + Qt 6**,
with optional GPU acceleration and support for very large search ranges.
Results match the verified reference implementation bit-for-bit.

[Download](#downloads) · **[📦 Version index (sorted by version number)](https://github.com/PillerBean/SlimeFinder/wiki/Version-Index)** · [Wiki](https://github.com/PillerBean/SlimeFinder/wiki) · [Features](#features) · [FAQ](#faq) · [Issue tracker](https://github.com/PillerBean/SlimeFinder/issues)

![SlimeFinder UI](docs/images/screenshot.png)

## Downloads

| Channel | Notes |
|---|---|
| **Stable (Latest)** | <https://github.com/PillerBean/SlimeFinder/releases/latest> |
| **Test / historical versions** | <https://github.com/PillerBean/SlimeFinder/releases> (`Pre-release` marks a test build; historical versions are binary archives) |

- Platform: Windows 10 1809+ / 11 x64;
- **Installer only**: `SlimeFinder-*-Setup.exe` (installs to Program Files by default; administrator permission required). Portable zip is discontinued; old zips remain in historical Releases;
- Updates: since v3.12.3 the app only notifies about new versions — no automatic download or installation. Download the Setup manually and verify SHA256;
- Current stable: **v3.13.18**; latest test: **v3.15.5** (Pre-release); **v3.15.6.0 is in development (unreleased)**. Stable status of **v3.12.3 / v3.14.0** was withdrawn; always use Releases as the source of truth.

## Features

- **Java / Bedrock** slime chunk detection; strict pattern/scan paths are cross-checked against the reference implementation
- **Pattern search**: custom patterns (2×2, border, single cell, …) with rotation matching
- **Farm search**: single-farm AFK ring coverage planning; multi-farm joint optimization for multiple portals

## Quick start

1. Get `SlimeFinder-*-Setup.exe` from Releases and follow the installer (administrator permission required);
2. Launch `SlimeFinder.exe` from the Start menu or desktop;
3. Choose Java/Bedrock, the world seed, search range, and pattern or farm search (single/multi), then click **Start search**;
4. GPU acceleration is optional (Settings → Performance); enable it for newer GPUs.

## System requirements

- Windows 10 1809+ / 11 x64;
- No separate Qt/runtime installation needed (the release package bundles required runtimes);
- GPU acceleration requires a working OpenCL driver (AMD / NVIDIA / Intel; falls back to CPU automatically on failure).

## Privacy & anonymous telemetry

The program runs offline by default and **anonymous telemetry is off by default**. You can opt in via
Help → Anonymous telemetry (help improve). When enabled it sends version, platform/hardware, game edition,
world seed, search settings, result summary/coordinates, and timing/speed data to improve the program.
It never sends save paths, log contents, accounts, or persistent IDs; the server does not store IP addresses.
See [docs/privacy.md](docs/privacy.md) for details.

## FAQ

- **Antivirus false positive**: the binary is not code-signed; some antivirus products may flag it.
  Download only from this repository's Releases and verify `SHA256SUMS`; add an exclusion if needed.
- **GPU does not help**: update your GPU driver; for small ranges or few hits the fixed GPU overhead dominates
  and CPU may be faster.
- **Update check fails**: automatic mode tries speed-tested mirrors; if it still fails, use
  "Open the cloud download page (fallback)".
- **Old versions**: Releases keeps historical binary archives; source code for old versions is not kept.

More in the [Wiki / FAQ](https://github.com/PillerBean/SlimeFinder/wiki) or [Issues](https://github.com/PillerBean/SlimeFinder/issues).

## Known limitations

- **Windows 10 1809+ / Windows 11 x64 only**; no official macOS/Linux build, and 32-bit Windows / Windows 11 ARM64 are not officially supported (this package is x64).
- **The installer is not code-signed**; SmartScreen or some antivirus tools may warn or misreport it. Download only from this repository's Releases and verify `SHA256SUMS`.
- **Internal diagnostics are Simplified Chinese by design**: logs and detailed error information do not follow the UI language (the UI itself supports Simplified/Traditional Chinese and English).
- **Uninstalling removes the install directory contents**: user config, cache and logs live there; back up any `config.json` or cache you need before uninstalling.
- **GPU acceleration is optional**: without a working OpenCL driver the app falls back to CPU with identical results; very large searches may still take a long time or need a built cache.

## Building from source

```bat
:: Requires VS2022, CMake 3.20+, Qt 6.11 msvc2022_64
cmd /c scripts\build\build_repo.cmd
build\slime_tests.exe --unit
```

For details (packaging, installer, self-test), see [docs/build_instructions.md](docs/build_instructions.md).

## Versioning & release rules

- The version comes from `APP_VERSION` in `src/platform/windows/app.rc` and uses four segments `a.b.c.d` (current dev version `3.15.6.0`); see [docs/versioning.md](docs/versioning.md);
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

## Author & feedback

- Author: PillerBean
- Bilibili: <https://space.bilibili.com/1413251461>
- Issues / feature requests: <https://github.com/PillerBean/SlimeFinder/issues>
