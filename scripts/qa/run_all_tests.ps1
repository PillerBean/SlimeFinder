# run_all_tests.ps1 - 全量回归：构建/单元/内核/参考对拍/集成测试/探针/GUI
#   用法: .\scripts\qa\run_all_tests.ps1 [-SkipGui] [-LogDir build\regress]
param(
    [switch]$SkipGui,
    [string]$LogDir = "build\regress"
)
$ErrorActionPreference = "Continue"
$repo = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path))
Set-Location $repo
# Qt 运行库：i18n/缓存 zip 等测试依赖 QtCore/QtGui DLL。
$qtBin = if ($env:QT_BIN) { $env:QT_BIN } else { "C:\Qt\6.11.2\msvc2022_64\bin" }
if (Test-Path $qtBin) { $env:PATH = "$qtBin;$env:PATH" }
New-Item -ItemType Directory -Force -Path $LogDir | Out-Null
$stamp = Get-Date -Format "yyyyMMdd-HHmmss"
$log = Join-Path $LogDir "regress-$stamp.log"
$failed = New-Object System.Collections.Generic.List[string]

function Step([string]$name, [scriptblock]$body) {
    Write-Host "== $name =="
    $global:LASTEXITCODE = 0
    try { & $body } catch { Write-Host "  [异常] $_" }
    if ($global:LASTEXITCODE -ne 0) { $failed.Add($name); Write-Host ("  [FAIL] {0} (exit {1})" -f $name, $global:LASTEXITCODE) }
}

# 1) 增量构建
Step "构建" {
    & cmd.exe /c "scripts\build\build_repo.cmd" *> (Join-Path $LogDir "build.log")
    $errs = Select-String -Path (Join-Path $LogDir "build.log") -Pattern "error C|error LNK" -ErrorAction SilentlyContinue
    if ($errs) { Write-Host $errs; $global:LASTEXITCODE = 1 } else { $global:LASTEXITCODE = 0 }
}

# 2) 单元测试
Step "单元测试" {
    & .\build\slime_tests.exe --unit 2>&1 | Tee-Object -Append $log | Out-Null
}

# 3) SIMD 内核
Step "SIMD 内核" {
    & .\build\slime_kernel_tests.exe 2>&1 | Tee-Object -Append $log | Out-Null
}

# 4) 参考实现对拍（严格图案/扫描）
Step "参考对拍" {
    py -3 tests\reference\verify_against_reference.py 2>&1 | Tee-Object -Append $log | Out-Null
}

# 5) 集成测试
$integration = @(
    "slime_afk_cancel_tests.exe",
    "slime_cache_band_tests.exe",
    "slime_cache_pack_tests.exe",
    "slime_cache_store_tests.exe",
    "slime_hit_estimate_tests.exe",
    "slime_i18n_tests.exe",
    "slime_kernel_tests.exe",
    "slime_memory_budget_tests.exe",
    "slime_multi_farm_tests.exe",
    "slime_probability_model_tests.exe",
    "slime_ring_synthetic_tests.exe",
    "slime_search_job_tests.exe",
    "slime_timing_estimate_tests.exe"
)
foreach ($exe in $integration) {
    $path = Join-Path "build" $exe
    if (Test-Path $path) {
        Step ("集成 " + $exe) { & $path 2>&1 | Tee-Object -Append $log | Out-Null }
    } else {
        Step ("集成 " + $exe) { Write-Host "  [MISSING] $path"; $global:LASTEXITCODE = 1 }
    }
}

# 6) 探针（无 GPU/缓存时由探针自行跳过）
$probes = @(
    @{ exe = "slime_ocl_probe.exe"; args = @() },
    @{ exe = "slime_bedrock_hash_check.exe"; args = @() },
    @{ exe = "slime_bedrock_chain_probe.exe"; args = @() },
    @{ exe = "cache_prescan_compare.exe"; args = @() }
)
foreach ($p in $probes) {
    $path = Join-Path "build" $p.exe
    if (Test-Path $path) {
        Step ("探针 " + $p.exe) { & $path @($p.args) 2>&1 | Tee-Object -Append $log | Out-Null }
    }
}
if ((Test-Path "build\slime_cache_real_probe.exe") -and (Test-Path "cache-official")) {
    Step "探针 真实缓存分带" {
        & .\build\slime_cache_real_probe.exe cache-official 2>&1 | Tee-Object -Append $log | Out-Null
    }
}

# 7) GUI 自检
if (-not $SkipGui) {
    Step "GUI 自检" {
        Get-Process SlimeFinder -ErrorAction SilentlyContinue | Stop-Process -Force
        & .\scripts\qa\gui_selftest.ps1 -LogDir (Join-Path $LogDir "gui") 2>&1 | Tee-Object -Append $log | Out-Null
    }
}

Write-Host ""
if ($failed.Count -eq 0) {
    Write-Host "全部回归通过 ✔（日志 $log）"
    exit 0
} else {
    Write-Host ("以下步骤失败：" + ($failed -join ", "))
    exit 1
}
