# build_installer.ps1 - build the v3.5.0 NSIS installer from dist\SlimeFinder (ASCII only!)
#
# Usage:  powershell -ExecutionPolicy Bypass -File scripts\release\build_installer.ps1
#
# Checks before compiling:
#   * NSIS (makensis.exe) is present (PATH, Program Files, or -NsisDir)
#   * the payload directory exists and carries the expected executable
#   * no runtime leftovers (cache / config / logs / crashes) are about to be packed
#     (a multi-GB cache file must never end up inside the installer)
param(
    [string]$Repo = "",
    [string]$NsisDir = "",
    [string]$Version = "3.18.1.11"
)
$ErrorActionPreference = "Stop"

if ([string]::IsNullOrWhiteSpace($Repo)) {
    $Repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
}
$payload = Join-Path $Repo "dist\SlimeFinder"
$nsi = Join-Path $Repo "packaging\windows\install.nsi"
$out = Join-Path $Repo ("dist\SlimeFinder-{0}-Setup.exe" -f $Version)

if (-not (Test-Path (Join-Path $payload "SlimeFinder.exe"))) {
    throw "payload missing: run scripts\release\package_release.ps1 first ($payload)"
}
$leftovers = Get-ChildItem $payload -Recurse -File -Include "*.slimecache", "*.cache", "*.legacy", "*.log", "*.dmp" -ErrorAction SilentlyContinue
if ($leftovers) {
    Write-Host "refusing to pack runtime leftovers:" -ForegroundColor Red
    $leftovers | ForEach-Object { Write-Host ("  " + $_.FullName) }
    throw "clean dist (run package_release.ps1) before building the installer"
}

# v3.15.5 (install readiness audit): guard the two payload mistakes that only show up after
# installation / on update:
#   * config.json in the payload overwrites the user's settings even when Setup runs with /UPDATE=1.
#     build_setup_release.ps1 removes it on purpose; running build_installer.ps1 directly must not
#     produce a Setup that silently resets settings.
#   * missing runtime/asset files produce an installer that cannot start on a clean machine.
if (Test-Path (Join-Path $payload "config.json")) {
    throw ("payload contains config.json: use build_setup_release.ps1 (removes it so /UPDATE=1 keeps " +
           "existing settings) or delete dist\SlimeFinder\config.json first")
}
$requiredPayload = @(
    "SlimeFinder.exe",
    "vcruntime140.dll", "vcruntime140_1.dll", "msvcp140.dll", "vcomp140.dll",
    "Qt6Core.dll", "Qt6Gui.dll", "Qt6Widgets.dll", "Qt6Network.dll",
    "platforms\qwindows.dll", "platforms\qoffscreen.dll", "platforms\qminimal.dll",
    "assets\i18n\zh-CN.json", "assets\i18n\zh-TW.json", "assets\i18n\en-US.json",
    "assets\help\tutorial-zh-CN.html", "assets\help\tutorial-zh-TW.html", "assets\help\tutorial-en-US.html",
    "assets\prescan\bedrock_fullmap.seeds",
    "config.zh.json", "config.zh-TW.json", "config.en.json",
    "build_date.txt"
)
$missingRequired = @()
foreach ($rel in $requiredPayload) {
    if (-not (Test-Path (Join-Path $payload $rel))) { $missingRequired += $rel }
}
if ($missingRequired.Count -gt 0) {
    Write-Host "payload is missing required release files:" -ForegroundColor Red
    $missingRequired | ForEach-Object { Write-Host ("  " + $_) }
    throw "incomplete payload; re-run scripts\release\package_release.ps1"
}

$makensis = $null
$cands = @()
if (-not [string]::IsNullOrWhiteSpace($NsisDir)) { $cands += (Join-Path $NsisDir "makensis.exe") }
$cmd = Get-Command makensis.exe -ErrorAction SilentlyContinue
if ($cmd) { $cands += $cmd.Source }
$cands += "C:\Program Files (x86)\NSIS\makensis.exe"
$cands += "C:\Program Files\NSIS\makensis.exe"
foreach ($c in $cands) {
    if ($c -and (Test-Path $c)) { $makensis = $c; break }
}
if (-not $makensis) { throw "makensis.exe not found (install NSIS or pass -NsisDir)" }
Write-Host ("NSIS: " + $makensis)

Remove-Item $out -Force -ErrorAction SilentlyContinue
& $makensis /V2 $nsi
if ($LASTEXITCODE -ne 0) { throw ("makensis failed with exit " + $LASTEXITCODE) }
if (-not (Test-Path $out)) { throw "installer not produced: $out" }

$f = Get-Item $out
$hash = (Get-FileHash $out -Algorithm SHA256).Hash
Write-Host ""
Write-Host ("installer: " + $f.FullName)
Write-Host ("size     : {0:N0} bytes" -f $f.Length)
Write-Host ("sha256   : " + $hash)
