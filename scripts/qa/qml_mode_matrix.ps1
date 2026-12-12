# qml_mode_matrix.ps1 - run QML search modes across platform x accelerator and
# collect the unified session outcome/result count. This is an integration
# matrix, not a replacement for the C++ real-seed quality matrix.
param(
    [string]$Repo = "",
    [int]$TimeoutMs = 15000
)
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrWhiteSpace($Repo)) {
    $Repo = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path))
}
Set-Location $Repo
$qml = Join-Path $Repo "build\SlimeFinderQml.exe"
$exe = Join-Path $Repo "build\SlimeFinderManual.exe"
if (-not (Test-Path $qml)) { throw "missing build\SlimeFinderQml.exe" }
Copy-Item $qml $exe -Force

$cfg = Join-Path $Repo "build\config.json"
$cfgBackup = [System.IO.File]::ReadAllText($cfg)
$utf8 = New-Object System.Text.UTF8Encoding($false)
$env:PATH = "C:\Qt\6.11.2\msvc2022_64\bin;$env:PATH"
$env:QT_QPA_PLATFORM = "windows"
$env:QT_QUICK_BACKEND = "software"
$env:QML2_IMPORT_PATH = "C:\Qt\6.11.2\msvc2022_64\qml"
$env:QML_IMPORT_PATH = "C:\Qt\6.11.2\msvc2022_64\qml"

$modes = @(
    @{ name = "pattern"; env = @{ SLIME_QML_MODE = "0"; SLIME_QML_PATTERN_GREEN = "1"; SLIME_QML_RADIUS = "20000" } },
    @{ name = "ring-fast"; timeoutMs = 20000; env = @{ SLIME_QML_MODE = "1"; SLIME_QML_RING_MODE = "0"; SLIME_QML_RADIUS = "5000" } },
    @{ name = "ring-balanced"; timeoutMs = 20000; env = @{ SLIME_QML_MODE = "1"; SLIME_QML_RING_MODE = "1"; SLIME_QML_RADIUS = "5000" } },
    @{ name = "ring-exact"; timeoutMs = 20000; env = @{ SLIME_QML_MODE = "1"; SLIME_QML_RING_MODE = "2"; SLIME_QML_RADIUS = "999" } },
    @{ name = "multi"; timeoutMs = 25000; env = @{ SLIME_QML_MODE = "2"; SLIME_QML_MULTI_HALF = "64" } }
)
$platforms = @(
    @{ id = 0; name = "java" },
    @{ id = 1; name = "bedrock" }
)
$rows = @()
$failed = 0

function Reset-Config([bool]$gpu) {
    $value = if ($gpu) { "true" } else { "false" }
    $text = $cfgBackup -replace '("enabled"\s*:\s*)(true|false)', ('${1}' + $value)
    [System.IO.File]::WriteAllText($cfg, $text, $utf8)
}
function Clear-QmlEnv {
    Get-ChildItem Env: | Where-Object { $_.Name -like 'SLIME_QML_*' } |
        ForEach-Object { Remove-Item ("Env:" + $_.Name) -ErrorAction SilentlyContinue }
}

try {
    foreach ($p in $platforms) {
        foreach ($gpu in @($false, $true)) {
            foreach ($m in $modes) {
                Clear-QmlEnv
                Reset-Config $gpu
                $env:SLIME_QML_STATE_TRACE = "1"
                $env:SLIME_QML_AUTOSTART = "1"
                $env:SLIME_QML_SEED = "12345"
                $env:SLIME_QML_TARGET = "1"
                $env:SLIME_QML_PLATFORM = [string]$p.id
                if ($gpu) { $env:SLIME_QML_GPU_ENABLED = "1" }
                foreach ($k in $m.env.Keys) { Set-Item ("Env:" + $k) ([string]$m.env[$k]) }
                $tag = $p.name + "-" + $(if ($gpu) { "gpu" } else { "cpu" }) + "-" + $m.name
                $log = Join-Path $env:TEMP ("qml-mode-" + $tag + ".log")
                Remove-Item $log -ErrorAction SilentlyContinue
                $env:SLIME_QML_LOG = $log
                $proc = Start-Process -FilePath $exe -PassThru
                $waitMs = if ($m.ContainsKey("timeoutMs")) { [int]$m.timeoutMs } else { $TimeoutMs }
                $deadline = [DateTime]::UtcNow.AddMilliseconds($waitMs)
                $resultLine = $null
                while ([DateTime]::UtcNow -lt $deadline) {
                    Start-Sleep -Milliseconds 250
                    if (Test-Path $log) {
                        $resultLine = Get-Content $log | Where-Object { $_ -match 'QML_RESULT' } | Select-Object -Last 1
                        if ($resultLine) { break }
                    }
                }
                if (-not $proc.HasExited) {
                    $proc.CloseMainWindow() | Out-Null
                    Start-Sleep -Milliseconds 400
                    if (-not $proc.HasExited) { Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue }
                }
                Start-Sleep -Milliseconds 150
                if (Test-Path $log) {
                    $lateResult = Get-Content $log | Where-Object { $_ -match 'QML_RESULT' } | Select-Object -Last 1
                    if ($lateResult) { $resultLine = $lateResult }
                }
                $session = if (Test-Path $log) {
                    @(Get-Content $log | Where-Object { $_ -match 'QML_SESSION' }) | Select-Object -Last 1
                } else { "" }
                $outcome = "timeout"
                $count = "-"
                if ($resultLine -match 'QML_RESULT\s+(\S+)\s+(\d+)') {
                    $outcome = $Matches[1]
                    $count = $Matches[2]
                } elseif ($session -match 'QML_SESSION\s+(empty|completed)') {
                    # Log flush can race the poll loop; a terminal session line is
                    # enough to classify the run, and the post-close rescan below
                    # fills in the result count when available.
                    $outcome = $Matches[1]
                    $count = "unknown"
                }
                if ($lateResult -and $lateResult -match 'QML_RESULT\s+(\S+)\s+(\d+)') {
                    $outcome = $Matches[1]
                    $count = $Matches[2]
                }
                $rows += [pscustomobject]@{
                    platform = $p.name; accelerator = $(if ($gpu) { "gpu" } else { "cpu" });
                    mode = $m.name; outcome = $outcome; resultCount = $count; session = $session
                }
                Write-Host ("{0,-28} outcome={1,-10} count={2}" -f $tag, $outcome, $count)
                if ($outcome -eq "timeout") { $failed++ }
            }
        }
    }
} finally {
    Clear-QmlEnv
    [System.IO.File]::WriteAllText($cfg, $cfgBackup, $utf8)
    Remove-Item $exe -Force -ErrorAction SilentlyContinue
}

$rows | Format-Table -AutoSize | Out-String | Write-Host
$csv = Join-Path $Repo "build\qml-mode-matrix.csv"
$rows | Export-Csv -Path $csv -NoTypeInformation -Encoding UTF8
Write-Host ("matrix: " + $rows.Count + " rows, timeouts=" + $failed + ", csv=" + $csv)
if ($failed -gt 0) { exit 1 }
exit 0
