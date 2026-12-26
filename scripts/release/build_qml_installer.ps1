# build_qml_installer.ps1 - build the official QML Setup.exe from dist\SlimeFinderQML.
#
# Usage (from the repository root):
#   powershell -ExecutionPolicy Bypass -File scripts\release\build_qml_installer.ps1
#
# The QML portable package is staged without user config/cache/logs, then packed by
# packaging\windows\install_qml.nsi (same install/uninstall semantics as the classic
# installer, but the payload is the QML build). The installer icon comes from
# assets\appicon.ico and is written explicitly with the NSIS Icon directive.
param(
    [string]$Version = "3.19.0.0",
    [string]$Repo = "",
    [string]$NsisDir = ""
)

$ErrorActionPreference = "Stop"
if ([string]::IsNullOrWhiteSpace($Repo)) {
    $Repo = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path))
}
Set-Location $Repo

$src = Join-Path $Repo "dist\SlimeFinderQML"
$payload = Join-Path $Repo "dist\SlimeFinderQMLInstallerPayload"
$setup = Join-Path $Repo ("dist\SlimeFinder-{0}-Setup.exe" -f $Version)
if (-not (Test-Path (Join-Path $src "SlimeFinderQml.exe"))) {
    throw "missing QML package: run scripts\release\package_qml_ui.ps1 first"
}

if (Test-Path $payload) { Remove-Item $payload -Recurse -Force }
New-Item -ItemType Directory -Force -Path $payload | Out-Null
# Never ship user config/cache/logs/timing/state files in the installer payload:
# /UPDATE=1 must keep existing settings, and verify_package_content.ps1 treats these as
# runtime leftovers. (The portable dist\SlimeFinderQML folder itself keeps the user's files.)
robocopy $src $payload /E /NFL /NDL /NJH /NJS `
    /XD cache logs crashes prescan_cache selftest_logs `
    /XF config.json config.json.legacy gpu_session.flag slime_cache.migrated `
        timing_samples.tsv timing_calibration.tsv timing_predictions.tsv `
        *.slimecache *.cache *.legacy *.log *.dmp | Out-Null
if ($LASTEXITCODE -gt 7) { throw ("robocopy failed: " + $LASTEXITCODE) }

$makensis = $null
if (-not [string]::IsNullOrWhiteSpace($NsisDir)) {
    $candidate = Join-Path $NsisDir "makensis.exe"
    if (Test-Path $candidate) { $makensis = $candidate }
}
if (-not $makensis) {
    $cmd = Get-Command makensis.exe -ErrorAction SilentlyContinue
    if ($cmd) { $makensis = $cmd.Source }
}
if (-not $makensis) {
    foreach ($candidate in @("C:\Program Files (x86)\NSIS\makensis.exe", "C:\Program Files\NSIS\makensis.exe")) {
        if (Test-Path $candidate) { $makensis = $candidate; break }
    }
}
if (-not $makensis) { throw "makensis.exe not found (install NSIS or pass -NsisDir)" }

Remove-Item $setup -Force -ErrorAction SilentlyContinue
Push-Location (Join-Path $Repo "packaging\windows")
try {
    & $makensis /V2 install_qml.nsi
    if ($LASTEXITCODE -ne 0) { throw ("makensis failed: " + $LASTEXITCODE) }
} finally {
    Pop-Location
}
if (-not (Test-Path $setup)) { throw "installer was not produced: $setup" }
$hash = (Get-FileHash $setup -Algorithm SHA256).Hash
Write-Host ("installer: {0}" -f $setup)
Write-Host ("size: {0:N0} B" -f (Get-Item $setup).Length)
Write-Host ("SHA256: {0}" -f $hash)
