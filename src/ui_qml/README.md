# SlimeFinder QML UI foundation

This is the opt-in Qt Quick/QML presentation-layer target for the v3.18 UI rebuild.
It is **not** the shipped executable yet. The existing Widgets UI remains the production UI
while the QML pages are migrated.

## Build

```bat
cmake -S . -B build -G Ninja
cmake --build build --target SlimeFinderQml -j 10
cmake --build build --target deploy_qml_ui
```

`SlimeFinder.exe --qml` delegates to `SlimeFinderQml.exe` when it exists in the
same directory. The classic Widgets UI remains the default during the parity period.

The target is named `SlimeFinderQml`. It is built only when explicitly requested; release packaging
continues to use `SlimeFinder`.

## Run

The Qt runtime must be on `PATH` when running from the build tree:

```bat
set PATH=C:\Qt\6.11.2\msvc2022_64\bin;%PATH%
set QML2_IMPORT_PATH=C:\Qt\6.11.2\msvc2022_64\qml
set QML_IMPORT_PATH=C:\Qt\6.11.2\msvc2022_64\qml
build\SlimeFinderQml.exe
```

Screenshot/test hook:

```bat
set QT_QPA_PLATFORM=windows
set QT_QUICK_BACKEND=software
set SLIME_QML_LOG=%TEMP%\slime-qml.log
set SLIME_QML_SHOT=%TEMP%\slime-qml.png
build\SlimeFinderQml.exe
```

`SLIME_QML_PAGE=1` or `2` opens the cache/settings pages directly. `SLIME_QML_SHOT`
captures the window and exits after one second.

## Current state

- App shell with sidebar, top bar, page Loader, activity strip.
- Theme singleton with light/dark tokens and motion tokens.
- Custom `AppButton`, `AppCard`, `Field`, `SegmentedControl`, `AppComboBox`, `AppSwitch`, `AppIcon`.
- Search: real pattern/single-farm/multi-farm runs, live results, map pan/zoom, ring coverage and multi-farm report.
- Settings: real AppSettings read/write (general/search/cache/log/advanced).
- Cache: pack list, local build, delete/clear, ZIP import via QML FileDialog, download dialog still legacy.
- Activity: progress/feedback/log/terminal; commands execute through CommandHost.
- Map: `MapView` QQuickPaintedItem wrapping MapPreviewWidget; GUI-thread frame cache.
- Self-authored SVG icons (ink/white/muted variants).
- Standalone deployment works with `windeployqt`.

## Not connected yet

- QML download-manifest/download-progress UI (legacy dialog remains).
- QML help/update/GPU/about dialogs.
- Prescan cache management tab.
- Remaining advanced settings fields.
- Default launcher flip and release packaging.
- i18n bridge (deliberately deferred).

## CMake note

`NO_IMPORT_SCAN` is set because the repository path contains non-ASCII characters and
Qt 6.11's configure-time `qmlimportscanner` mangles that path. Runtime imports are loaded
from the Qt installation; packaging will use `windeployqt` with the deployed QML modules.
