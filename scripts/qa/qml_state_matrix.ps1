# qml_state_matrix.ps1 - exercise QML session states and assert the unified trace.
# Requires a built build\SlimeFinderQml.exe and build\config.json.
param(
    [string]$Repo = "",
    [int]$IdleWaitMs = 900,
    [int]$RunWaitMs = 3500,
    [int]$CancelWaitMs = 5200,
    [int]$EmptyWaitMs = 12000
)
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrWhiteSpace($Repo)) {
    $Repo = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path))
}
Set-Location $Repo
$exe = Join-Path $Repo "build\SlimeFinderManual.exe"
$srcExe = Join-Path $Repo "build\SlimeFinderQml.exe"
if (-not (Test-Path $srcExe)) { throw "missing build\SlimeFinderQml.exe" }
Copy-Item $srcExe $exe -Force

$cfg = Join-Path $Repo "build\config.json"
$cfgBackup = [System.IO.File]::ReadAllText($cfg)
$utf8 = New-Object System.Text.UTF8Encoding($false)
$env:PATH = "C:\Qt\6.11.2\msvc2022_64\bin;$env:PATH"
$env:QT_QPA_PLATFORM = "windows"
$env:QT_QUICK_BACKEND = "software"
$env:QML2_IMPORT_PATH = "C:\Qt\6.11.2\msvc2022_64\qml"
$env:QML_IMPORT_PATH = "C:\Qt\6.11.2\msvc2022_64\qml"
$env:SLIME_QML_STATE_TRACE = "1"

$script:failed = 0
function Reset-Config {
    $text = $cfgBackup -replace '("enabled"\s*:\s*)true', '${1}false'
    [System.IO.File]::WriteAllText($cfg, $text, $utf8)
}
function Remove-TestEnv {
    Get-ChildItem Env: | Where-Object { $_.Name -like 'SLIME_QML_*' } |
        ForEach-Object { Remove-Item ("Env:" + $_.Name) -ErrorAction SilentlyContinue }
}
function Run-Scenario([string]$name, [int]$waitMs, [hashtable]$envMap) {
    Remove-TestEnv
    Reset-Config
    $env:SLIME_QML_STATE_TRACE = "1"
    foreach ($k in $envMap.Keys) { Set-Item ("Env:" + $k) ([string]$envMap[$k]) }
    $log = Join-Path $env:TEMP ("qml-state-" + $name + ".log")
    Remove-Item $log -ErrorAction SilentlyContinue
    $env:SLIME_QML_LOG = $log
    $p = Start-Process -FilePath $exe -PassThru
    Start-Sleep -Milliseconds $waitMs
    if (-not $p.HasExited) { $p.CloseMainWindow() | Out-Null; Start-Sleep -Milliseconds 500 }
    if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
    $text = if (Test-Path $log) { Get-Content $log -Raw } else { "" }
    $lines = @($text -split "`r?`n" | Where-Object { $_ -match 'QML_SESSION|QML_MULTI' })
    Write-Host ("== " + $name + " ==")
    $lines | ForEach-Object { Write-Host ("  " + $_) }
    return ,$lines
}
function Assert-Phase([string[]]$lines, [string]$phase, [string]$scenario) {
    if (-not ($lines | Where-Object { $_ -match ("QML_SESSION\s+" + $phase + "\b") })) {
        Write-Host ("  [FAIL] " + $scenario + " missing phase " + $phase) -ForegroundColor Red
        $script:failed++
    } else {
        Write-Host ("  [PASS] " + $scenario + " phase " + $phase) -ForegroundColor Green
    }
}
function Assert-Multi([string[]]$lines, [string]$pattern, [string]$scenario) {
    if (-not ($lines | Where-Object { $_ -match $pattern })) {
        Write-Host ("  [FAIL] " + $scenario + " missing " + $pattern) -ForegroundColor Red
        $script:failed++
    } else {
        Write-Host ("  [PASS] " + $scenario + " has " + $pattern) -ForegroundColor Green
    }
}

try {
    $idle = Run-Scenario "idle" $IdleWaitMs @{}
    Assert-Phase $idle "idle" "idle"

    $run = Run-Scenario "run" $RunWaitMs @{
        SLIME_QML_AUTOSTART = "1"; SLIME_QML_MODE = "0"; SLIME_QML_PATTERN_GREEN = "1";
        SLIME_QML_SEED = "12345"; SLIME_QML_RADIUS = "20000"
    }
    Assert-Phase $run "running" "run"

    $cancel = Run-Scenario "cancel" $CancelWaitMs @{
        SLIME_QML_AUTOSTART = "1"; SLIME_QML_MODE = "0"; SLIME_QML_PATTERN_GREEN = "1";
        SLIME_QML_SEED = "12345"; SLIME_QML_RADIUS = "1875000"; SLIME_QML_CANCEL_AFTER = "3000"
    }
    Assert-Phase $cancel "running" "cancel"
    # The engine acknowledges cancel quickly; the transient Cancelling phase is
    # covered by the C++ state-machine unit test. Here the user-visible outcome
    # must be running -> idle, never empty.
    Assert-Phase $cancel "idle" "cancel"
    if ($cancel | Where-Object { $_ -match 'QML_SESSION\s+empty' }) {
        Write-Host "  [FAIL] cancel unexpectedly produced Empty" -ForegroundColor Red
        $script:failed++
    }

    # v3.18.5：多传送门农场正式化后的取消/完成状态（与单人共用同一运行状态机）。
    $multiCancel = Run-Scenario "multi_cancel" 7000 @{
        SLIME_QML_AUTOSTART = "1"; SLIME_QML_MODE = "2"; SLIME_QML_SEED = "52";
        SLIME_QML_MULTI_HALF = "512"; SLIME_QML_CANCEL_AFTER = "2500"; SLIME_QML_GPU_ENABLED = "0"
    }
    Assert-Multi $multiCancel 'QML_MULTI\s+running' "multi_cancel"
    Assert-Multi $multiCancel 'QML_MULTI\s+cancelled' "multi_cancel"

    $multiComplete = Run-Scenario "multi_complete" 18000 @{
        SLIME_QML_AUTOSTART = "1"; SLIME_QML_MODE = "2"; SLIME_QML_SEED = "52";
        SLIME_QML_MULTI_HALF = "8"; SLIME_QML_GPU_ENABLED = "0"
    }
    Assert-Multi $multiComplete 'QML_MULTI\s+running' "multi_complete"
    Assert-Multi $multiComplete 'QML_MULTI\s+complete' "multi_complete"

    # Empty-by-search is covered by the C++ state-machine unit test; a live
    # empty run depends on search duration and is intentionally not asserted here.
} finally {
    Remove-TestEnv
    [System.IO.File]::WriteAllText($cfg, $cfgBackup, $utf8)
    Remove-Item $exe -Force -ErrorAction SilentlyContinue
}

if ($script:failed -eq 0) {
    Write-Host "QML state matrix: ALL PASS" -ForegroundColor Green
    exit 0
}
Write-Host ("QML state matrix: " + $script:failed + " failure(s)") -ForegroundColor Red
exit 1
