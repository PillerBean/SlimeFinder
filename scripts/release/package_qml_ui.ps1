# package_qml_ui.ps1 - build a portable SlimeFinder QML UI folder.
#
# This is the migration-period portable package. It intentionally does NOT
# replace the official Inno Setup release pipeline yet; it produces:
#   dist\SlimeFinderQML\SlimeFinder.exe       (launcher, QML by default)
#   dist\SlimeFinderQML\SlimeFinderQml.exe    (QML UI)
#   dist\SlimeFinderQML\SlimeFinderClassic.exe (not copied; use --classic on the launcher)
#   dist\SlimeFinderQML\qml\...               (Qt Quick runtime modules)
#   dist\SlimeFinderQML\assets\...            (i18n/help/prescan)
#
# Usage:
#   powershell -ExecutionPolicy Bypass -File scripts\release\package_qml_ui.ps1
# Optional: -BuildDir build -DistDir dist\SlimeFinderQML -QtDir C:\Qt\6.11.2\msvc2022_64

param(
    [string]$BuildDir = "build",
    [string]$DistDir = "dist\SlimeFinderQML",
    [string]$QtDir = "C:\Qt\6.11.2\msvc2022_64"
)

$ErrorActionPreference = "Stop"
$Repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (-not (Test-Path (Join-Path $Repo "CMakeLists.txt"))) {
    $Repo = (Get-Location).Path
}
Set-Location $Repo

$qmlExe = Join-Path $BuildDir "SlimeFinderQml.exe"
$launcher = Join-Path $BuildDir "SlimeFinder.exe"
if (-not (Test-Path $qmlExe)) { throw "missing $qmlExe; build target SlimeFinderQml first" }
if (-not (Test-Path $launcher)) { throw "missing $launcher; build target SlimeFinder first" }

Write-Host "== SlimeFinder QML portable package ==" -ForegroundColor Cyan
if (Test-Path $DistDir) { Remove-Item $DistDir -Recurse -Force }
New-Item -ItemType Directory -Force -Path $DistDir | Out-Null

Copy-Item $launcher (Join-Path $DistDir "SlimeFinder.exe") -Force
Copy-Item $qmlExe (Join-Path $DistDir "SlimeFinderQml.exe") -Force

# qt_add_qml_module also emits a filesystem module directory in the build tree.
# Keep it next to the executable; the generated qmldir prefers that path for
# development builds and QML resolves Main.qml from here.
$qmlModuleDir = Join-Path $BuildDir "SlimeFinder"
if (Test-Path $qmlModuleDir) {
    Copy-Item $qmlModuleDir (Join-Path $DistDir "SlimeFinder") -Recurse -Force
} else {
    Write-Warning "QML module directory not found: $qmlModuleDir"
}

$vctools = $env:VCToolsRedistDir
$vcDlls = @("msvcp140.dll", "vcruntime140.dll", "vcruntime140_1.dll", "concrt140.dll")
foreach ($dll in $vcDlls) {
    $from = $null
    if ($vctools) {
        $candidate = Join-Path $vctools ("x64\" + $dll)
        if (Test-Path $candidate) { $from = $candidate }
    }
    if (-not $from) {
        $candidate = Join-Path $env:WINDIR ("System32\" + $dll)
        if (Test-Path $candidate) { $from = $candidate }
    }
    if ($from) { Copy-Item $from (Join-Path $DistDir $dll) -Force }
}

$windeployqt = Join-Path $QtDir "bin\windeployqt.exe"
if (-not (Test-Path $windeployqt)) { throw "windeployqt not found: $windeployqt" }
Write-Host "  + windeployqt (with QML scan)"
& $windeployqt --release --no-translations --no-compiler-runtime `
    --qmldir (Join-Path $Repo "src\ui_qml") --dir $DistDir (Join-Path $DistDir "SlimeFinderQml.exe") | Out-Null
if ($LASTEXITCODE -ne 0) { throw "windeployqt failed" }

# Keep offscreen/minimal platform plugins in the official package so in-package GUI
# self-tests and headless verification work (same contract as the classic package).
$platDir = Join-Path $DistDir "platforms"
if (-not (Test-Path $platDir)) { New-Item -ItemType Directory -Force -Path $platDir | Out-Null }
foreach ($pl in @("qoffscreen.dll", "qminimal.dll")) {
    $srcPl = Join-Path $QtDir ("plugins\platforms\" + $pl)
    if (Test-Path $srcPl) { Copy-Item $srcPl (Join-Path $platDir $pl) -Force }
}

foreach ($sub in @("i18n", "help", "prescan", "fonts")) {
    $src = Join-Path $Repo ("assets\" + $sub)
    $dst = Join-Path $DistDir ("assets\" + $sub)
    if (Test-Path $src) {
        New-Item -ItemType Directory -Force -Path $dst | Out-Null
        Copy-Item (Join-Path $src "*") $dst -Force
    }
}

$config = @"
{
  "cache": { "maxSizeMB": 5120 },
  "gpu": { "enabled": false }
}
"@
Set-Content -Path (Join-Path $DistDir "config.json") -Value $config -Encoding UTF8
Set-Content -Path (Join-Path $DistDir "build_date.txt") -Value (Get-Date -Format "yyyy-MM-dd") -Encoding ASCII

Write-Host ("  = {0}" -f $DistDir) -ForegroundColor Green
Write-Host "  launch: dist\SlimeFinderQML\SlimeFinder.exe"
Write-Host "  classic fallback: dist\SlimeFinderQML\SlimeFinder.exe --classic"
