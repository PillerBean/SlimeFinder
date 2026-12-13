# verify_package_content.ps1 - static release-content verification (v3.15.5 hardening).
#
# READ-ONLY and NO ELEVATION: it never runs the installer, never builds/packages anything and
# never writes outside the console. It is meant to run before/after packaging to catch:
#   1) version metadata drift between the build/release sources,
#   2) missing pre-install/environment gates or uninstall/registry entries in install.nsi,
#   3) missing payload files (Qt runtime, app-local MSVC runtime, Qt platform plugins,
#      i18n/help assets, per-language default configs) or forbidden runtime leftovers,
#   4) optional Setup.exe sanity (name / size / version info).
#
# Version source of truth: "#define APP_VERSION" in src/platform/windows/app.rc
# (four-part release a.b.c.d, e.g. "3.15.5.1"), matching scripts/qa/audit_corruption.py.
#
# Usage (from the SlimeFinder directory, or pass -Repo):
#   pwsh -File scripts\release\verify_package_content.ps1
#   pwsh -File scripts\release\verify_package_content.ps1 -Strict        # WARN counts as FAIL
#   pwsh -File scripts\release\verify_package_content.ps1 -PayloadDir dist\SlimeFinder
# Exit codes: 0 = no FAIL (WARN allowed unless -Strict), 1 = at least one FAIL.
#
# This file is intentionally ASCII-only so it parses identically under Windows PowerShell 5.1
# (ANSI default) and PowerShell 7 (UTF-8 default), like the other scripts/release/*.ps1 files.

param(
    [string]$Repo = "",
    [string]$Version = "",
    [string]$PayloadDir = "",
    [string]$SetupPath = "",
    [switch]$Strict
)

$ErrorActionPreference = "Continue"
$script:results = @()
$script:failCount = 0
$script:warnCount = 0
$script:skipCount = 0

function Add-Result([string]$level, [string]$area, [string]$name, [string]$detail) {
    if ($level -eq "FAIL") { $script:failCount++ }
    elseif ($level -eq "WARN") { $script:warnCount++ }
    elseif ($level -eq "SKIP") { $script:skipCount++ }
    $script:results += [pscustomobject]@{ Level = $level; Area = $area; Check = $name; Detail = $detail }
    $color = "Gray"
    if ($level -eq "PASS") { $color = "Green" }
    elseif ($level -eq "WARN") { $color = "Yellow" }
    elseif ($level -eq "FAIL") { $color = "Red" }
    Write-Host ("[{0}] {1} - {2}{3}" -f $level, $area, $name, $(if ($detail) { ": " + $detail } else { "" })) -ForegroundColor $color
}
function Pass([string]$area, [string]$name, [string]$detail = "") { Add-Result "PASS" $area $name $detail }
function Warn([string]$area, [string]$name, [string]$detail = "") { Add-Result "WARN" $area $name $detail }
function Fail([string]$area, [string]$name, [string]$detail = "") { Add-Result "FAIL" $area $name $detail }
function Skip([string]$area, [string]$name, [string]$detail = "") { Add-Result "SKIP" $area $name $detail }

# Read a text file that may be UTF-8 (with/without BOM) or UTF-16LE (NSIS install.nsi).
function Read-AnyText([string]$path) {
    $bytes = [System.IO.File]::ReadAllBytes($path)
    if ($bytes.Length -ge 2 -and $bytes[0] -eq 0xFF -and $bytes[1] -eq 0xFE) {
        return [System.Text.Encoding]::Unicode.GetString($bytes)
    }
    $text = [System.Text.Encoding]::UTF8.GetString($bytes)
    # Strip a decoded UTF-8 BOM so ConvertFrom-Json / regex start at the real content.
    if ($text.Length -gt 0 -and [int][char]$text[0] -eq 0xFEFF) { $text = $text.Substring(1) }
    return $text
}

function Find-TextGroup([string]$text, [string]$pattern) {
    $m = [regex]::Match($text, $pattern)
    if ($m.Success) { return $m.Groups[1].Value }
    return ""
}

if ([string]::IsNullOrWhiteSpace($Repo)) {
    $Repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
}
$Repo = (Resolve-Path $Repo).Path
Set-Location $Repo
Write-Host "== static package content verification ==" -ForegroundColor Cyan
Write-Host "repo: $Repo"

# ---------------------------------------------------------------- 1) version source of truth
$rcPath = Join-Path $Repo "src\platform\windows\app.rc"
if (-not (Test-Path $rcPath)) {
    Fail "version" "app.rc exists" "missing $rcPath"
    Write-Host "cannot continue without app.rc" -ForegroundColor Red
    exit 1
}
$rcText = Read-AnyText $rcPath
$appVersion4 = Find-TextGroup $rcText '#define\s+APP_VERSION\s+"([0-9]+(?:\.[0-9]+)+)"'
if ([string]::IsNullOrWhiteSpace($appVersion4)) {
    Fail "version" "app.rc APP_VERSION" "cannot find #define APP_VERSION"
    exit 1
}
$parts = $appVersion4.Split('.')
if ($parts.Count -ne 4) {
    Fail "version" "app.rc APP_VERSION" "expected four-part a.b.c.d, got $appVersion4"
    exit 1
}
$expected = $appVersion4
if (-not [string]::IsNullOrWhiteSpace($Version) -and $Version -ne $expected) {
    Fail "version" "-Version argument" "-Version=$Version does not match app.rc APP_VERSION $appVersion4 (expected $expected)"
}
Pass "version" "APP_VERSION source of truth" "app.rc APP_VERSION=$appVersion4 => release $expected"

# Every current-facing version literal must equal the version this tree builds.
$versionChecks = @(
    @{ Area = "version"; Name = "CMakeLists project VERSION"; Path = "CMakeLists.txt"; Pattern = 'project\s*\(\s*SlimeFinder\s+VERSION\s+([0-9.]+)' },
    @{ Area = "version"; Name = "main.cpp kVersion"; Path = "src\app\main.cpp"; Pattern = 'kVersion\s*=\s*"v([0-9.]+)"' },
    @{ Area = "version"; Name = "main.cpp setApplicationVersion"; Path = "src\app\main.cpp"; Pattern = 'setApplicationVersion\s*\(\s*QStringLiteral\("([0-9.]+)"\)' },
    @{ Area = "version"; Name = "MainWindow.cpp kAppVersion"; Path = "src\gui\mainwindow\MainWindow.cpp"; Pattern = 'kAppVersion\s*=\s*"v([0-9.]+)"' },
    @{ Area = "version"; Name = "install.nsi APP_VERSION"; Path = "packaging\windows\install.nsi"; Pattern = '!define\s+APP_VERSION\s+"([0-9.]+)"' },
    @{ Area = "version"; Name = "package_release.ps1 -Version default"; Path = "scripts\release\package_release.ps1"; Pattern = '\[string\]\$Version\s*=\s*"([0-9.]+)"' },
    @{ Area = "version"; Name = "build_installer.ps1 -Version default"; Path = "scripts\release\build_installer.ps1"; Pattern = '\[string\]\$Version\s*=\s*"([0-9.]+)"' },
    @{ Area = "version"; Name = "build_setup_release.ps1 -Version default"; Path = "scripts\release\build_setup_release.ps1"; Pattern = '\[string\]\$Version\s*=\s*"([0-9.]+)"' }
)
foreach ($c in $versionChecks) {
    $p = Join-Path $Repo $c.Path
    if (-not (Test-Path $p)) { Fail $c.Area $c.Name "missing $($c.Path)"; continue }
    $found = Find-TextGroup (Read-AnyText $p) $c.Pattern
    if ([string]::IsNullOrWhiteSpace($found)) {
        Fail $c.Area $c.Name "pattern not found in $($c.Path)"
    } elseif ($found -ne $expected) {
        Fail $c.Area $c.Name "$($c.Path) says $found, expected $expected"
    } else {
        Pass $c.Area $c.Name $found
    }
}

# README dev-version statements must mention the version this tree builds (3 languages in sync).
foreach ($readme in @("README.md", "README.en.md", "README.zh-TW.md")) {
    $p = Join-Path $Repo $readme
    if (-not (Test-Path $p)) { Fail "docs" "README version" "missing $readme"; continue }
    if ((Read-AnyText $p).Contains("v$expected")) {
        Pass "docs" "README version ($readme)" "mentions v$expected"
    } else {
        Fail "docs" "README version ($readme)" "does not mention v$expected"
    }
}

# README stable/beta statements must match version.json / version-beta.json (catch stale README
# after a release: the manifests are only pushed after the Release assets exist).
$manifestChecks = @(
    @{ Area = "docs"; Name = "version.json manifest"; Path = "version.json"; Expect = "" },
    @{ Area = "docs"; Name = "version-beta.json manifest"; Path = "version-beta.json"; Expect = "" }
)
$manifestVersion = @{}
foreach ($m in $manifestChecks) {
    $p = Join-Path $Repo $m.Path
    if (-not (Test-Path $p)) { Fail $m.Area $m.Name "missing $($m.Path)"; continue }
    try {
        $j = Read-AnyText $p | ConvertFrom-Json
        $ver = [string]$j.version
        $tag = [string]$j.tag
        if ([string]::IsNullOrWhiteSpace($ver)) {
            Fail $m.Area $m.Name "no version field"
        } elseif ($tag -ne ("v" + $ver)) {
            Fail $m.Area $m.Name "tag=$tag does not match version=$ver"
        } else {
            $manifestVersion[$m.Path] = $ver
            Pass $m.Area $m.Name "v$ver ($tag)"
        }
    } catch {
        Fail $m.Area $m.Name "invalid JSON: $($_.Exception.Message)"
    }
}
$readmeStatementChecks = @(
    @{ File = "README.md"; Stable = '\u5f53\u524d\u6b63\u5f0f\u7248\uff1a\*\*v([0-9.]+)\*\*'; Beta = '\u6700\u65b0\u6d4b\u8bd5\u7248\uff1a\*\*v([0-9.]+)\*\*' },
    @{ File = "README.en.md"; Stable = 'Current stable: \*\*v([0-9.]+)\*\*'; Beta = 'latest test: \*\*v([0-9.]+)\*\*' },
    @{ File = "README.zh-TW.md"; Stable = '\u76ee\u524d\u6b63\u5f0f\u7248\uff1a\*\*v([0-9.]+)\*\*'; Beta = '\u6700\u65b0\u6e2c\u8a66\u7248\uff1a\*\*v([0-9.]+)\*\*' }
)
$stableVer = $manifestVersion["version.json"]
$betaVer = $manifestVersion["version-beta.json"]
foreach ($rc in $readmeStatementChecks) {
    $p = Join-Path $Repo $rc.File
    if (-not (Test-Path $p)) { continue }
    $text = Read-AnyText $p
    $stableFound = Find-TextGroup $text $rc.Stable
    $betaFound = Find-TextGroup $text $rc.Beta
    if ([string]::IsNullOrWhiteSpace($stableFound)) {
        Fail "docs" "README stable/beta statement ($($rc.File))" "cannot parse stable version statement"
    } elseif ([string]::IsNullOrWhiteSpace($betaFound) -and $betaVer -ne $stableVer) {
        Fail "docs" "README stable/beta statement ($($rc.File))" "cannot parse latest-test version statement while beta manifest differs from stable"
    } elseif ($stableVer -and $stableFound -ne $stableVer) {
        Fail "docs" "README stable version ($($rc.File))" "README says v$stableFound, version.json says v$stableVer"
    } elseif ($betaVer -and -not [string]::IsNullOrWhiteSpace($betaFound) -and $betaFound -ne $betaVer) {
        Fail "docs" "README beta version ($($rc.File))" "README says v$betaFound, version-beta.json says v$betaVer"
    } else {
        Pass "docs" "README stable/beta statement ($($rc.File))" "stable=v$stableFound beta=v$betaFound"
    }
}

# Stable-release documentation requirements: release notes with the mandatory sections.
# Missing notes are only a WARN during development; once the file exists the sections are enforced.
# Section names are matched with .NET regex \uXXXX escapes so this script stays ASCII-only
# (Windows PowerShell 5.1 reads .ps1 files as ANSI, so non-ASCII literals would be mojibake):
#   changes / verification / compatibility / known limitations / installer
$notesPath = Join-Path $Repo ("docs\release_notes\v{0}.md" -f $expected)
if (-not (Test-Path $notesPath)) {
    Warn "docs" "release notes v$expected" "docs/release_notes/v$expected.md missing; required before a stable release (sections: changes / verification / compatibility / known limitations / installer)"
} else {
    $notesText = Read-AnyText $notesPath
    $requiredSections = @(
        @{ Name = "changes"; Pattern = '\u672c\u7248\u91cd\u70b9' },
        @{ Name = "verification"; Pattern = '\u9a8c\u8bc1' },
        @{ Name = "compatibility"; Pattern = '\u517c\u5bb9\u6027' },
        @{ Name = "known limitations"; Pattern = '\u5df2\u77e5\u9650\u5236' },
        @{ Name = "installer"; Pattern = '\u5b89\u88c5\u5305' }
    )
    $missingSections = @()
    foreach ($s in $requiredSections) {
        if (-not [regex]::IsMatch($notesText, $s.Pattern)) { $missingSections += $s.Name }
    }
    if ($missingSections.Count -eq 0) {
        Pass "docs" "release notes v$expected sections" "changes/verification/compatibility/known limitations/installer"
    } else {
        Fail "docs" "release notes v$expected sections" ("missing sections: " + ($missingSections -join ", "))
    }
}

# app.rc fixed VERSIONINFO numbers (FILEVERSION/PRODUCTVERSION) are read by tools that ignore
# StringFileInfo. They are not covered by audit_corruption.py; keep them aligned with APP_VERSION.
$fixedMatch = [regex]::Match($rcText, 'FILEVERSION\s+([0-9]+),([0-9]+),([0-9]+),([0-9]+)')
$prodMatch = [regex]::Match($rcText, 'PRODUCTVERSION\s+([0-9]+),([0-9]+),([0-9]+),([0-9]+)')
$wantFixed = "$($parts[0]),$($parts[1]),$($parts[2]),$($parts[3])"
if (-not $fixedMatch.Success -or -not $prodMatch.Success) {
    Warn "version" "app.rc fixed version fields" "FILEVERSION/PRODUCTVERSION not found"
} else {
    $haveFixed = "$($fixedMatch.Groups[1].Value),$($fixedMatch.Groups[2].Value),$($fixedMatch.Groups[3].Value),$($fixedMatch.Groups[4].Value)"
    if ($haveFixed -ne $wantFixed) {
        Warn "version" "app.rc FILEVERSION/PRODUCTVERSION" "fixed version $haveFixed != expected $wantFixed; bump it with APP_VERSION at release time"
    } else {
        Pass "version" "app.rc FILEVERSION/PRODUCTVERSION" $haveFixed
    }
}

# Built exe VERSIONINFO (if a build is present): string FileVersion/ProductVersion.
$builtExe = Join-Path $Repo "build\SlimeFinder.exe"
if (Test-Path $builtExe) {
    $vi = (Get-Item $builtExe).VersionInfo
    $fvOk = ($vi.FileVersion -like "$expected*")
    $pvOk = ($vi.ProductVersion -like "$expected*")
    if ($fvOk -and $pvOk) {
        Pass "version" "built SlimeFinder.exe VERSIONINFO" "FileVersion=$($vi.FileVersion) ProductVersion=$($vi.ProductVersion)"
    } else {
        Fail "version" "built SlimeFinder.exe VERSIONINFO" "FileVersion=$($vi.FileVersion) ProductVersion=$($vi.ProductVersion), expected $expected.x"
    }
} else {
    Skip "version" "built SlimeFinder.exe VERSIONINFO" "build\SlimeFinder.exe not present"
}

# ---------------------------------------------------------------- 2) installer script static gates
$nsiPath = Join-Path $Repo "packaging\windows\install.nsi"
if (-not (Test-Path $nsiPath)) {
    Fail "installer" "install.nsi exists" "missing $nsiPath"
} else {
    $nsi = Read-AnyText $nsiPath
    $nsiRegex = 'Unicode\s+true|RequestExecutionLevel\s+admin|MUI2\.nsh|MUI_PAGE_WELCOME|MUI_PAGE_DIRECTORY|MUI_PAGE_COMPONENTS|MUI_PAGE_INSTFILES|MUI_PAGE_FINISH|MUI_UNPAGE_CONFIRM|MUI_UNPAGE_INSTFILES|MUI_LANGUAGE\s+"SimpChinese"|MUI_LANGUAGE\s+"TradChinese"|MUI_LANGUAGE\s+"English"|\$\{RunningX64\}|\$\{AtLeastWin10\}|17763|MIN_DISK_MB\s+300|SetErrorLevel\s+2|SetErrorLevel\s+3|SetErrorLevel\s+4|WriteUninstaller|UNINST_KEY|DisplayVersion|DisplayIcon|UninstallString|QuietUninstallString|EstimatedSize|DeleteRegKey\s+HKLM|SetShellVarContext\s+all|SMPROGRAMS|DESKTOP|/UPDATE=|IfErrors|config\.json\.legacy|config\.zh\.json|config\.zh-TW\.json|config\.en\.json|File\s+/r\s+"\$\{SOURCE_DIR\}|OutFile\s+"[^"]*SlimeFinder-\$\{APP_VERSION\}-Setup\.exe|InstallDirRegKey|\.onInit'
    $gateNames = @(
        "Unicode NSIS build", "admin execution level", "MUI2 include", "welcome page", "directory page",
        "components page", "install page", "finish page", "uninstall confirm page", "uninstall files page",
        "SimpChinese language", "TradChinese language", "English language", "64-bit gate",
        "Windows 10 gate", "1809 build gate", "300 MB disk gate", "x64 failure exit 2",
        "OS failure exit 3", "disk failure exit 4", "uninstaller written", "uninstall registry key",
        "DisplayVersion registry", "DisplayIcon registry", "UninstallString registry",
        "QuietUninstallString registry", "EstimatedSize registry", "uninstall registry cleanup",
        "all-users shell context", "start menu shortcuts", "desktop shortcut", "/UPDATE=1 detection",
        "optional-update branch", "old config renamed .legacy", "zh default config", "zh-TW default config",
        "en default config", "payload copy", "Setup output name", "InstallDir remembered", ".onInit gate hook"
    )
    $gatePatterns = $nsiRegex.Split('|')
    for ($i = 0; $i -lt $gateNames.Count; $i++) {
        if ([regex]::IsMatch($nsi, $gatePatterns[$i])) {
            Pass "installer" $gateNames[$i]
        } else {
            Fail "installer" $gateNames[$i] "required directive/pattern missing in install.nsi"
        }
    }
    $setRegViewCount = ([regex]::Matches($nsi, 'SetRegView\s+64')).Count
    if ($setRegViewCount -ge 2) {
        Pass "installer" "64-bit registry view (install+uninstall)" "SetRegView 64 x$setRegViewCount"
    } else {
        Fail "installer" "64-bit registry view (install+uninstall)" "SetRegView 64 appears $setRegViewCount time(s), expected >= 2"
    }
    $allUsersCount = ([regex]::Matches($nsi, 'SetShellVarContext\s+all')).Count
    if ($allUsersCount -ge 2) {
        Pass "installer" "all-users shortcut context (install+uninstall)" "x$allUsersCount"
    } else {
        Fail "installer" "all-users shortcut context (install+uninstall)" "appears $allUsersCount time(s), expected >= 2"
    }

    # Hardening observations (not hard failures, but must stay visible in the release log).
    if (-not [regex]::IsMatch($nsi, 'VIProductVersion')) {
        Warn "installer" "Setup.exe VERSIONINFO" "install.nsi has no VIProductVersion => Setup.exe property/version is empty (uninstall registry DisplayVersion is still correct)"
    }
    if ([regex]::IsMatch($nsi, 'DeleteRegKey\s+HKLM\s+"Software\\Classes\\\.cache"')) {
        Warn "installer" "uninstall deletes HKLM\Software\Classes\.cache" "installer never creates this association; deleting it may remove another application's .cache registration"
    }
    if ([regex]::IsMatch($nsi, 'RMDir\s+/r\s+"\$INSTDIR"')) {
        Warn "installer" "uninstall removes whole install dir" "user config/cache/logs are deleted with the folder by design; document before stable release"
    }
    Warn "installer" "running-app guard" "installer does not detect a running SlimeFinder.exe; update with the app still starting can hit locked files (200 ms quit delay in UpdateDialog)"
}

# ---------------------------------------------------------------- 3) payload content
if ([string]::IsNullOrWhiteSpace($PayloadDir)) { $PayloadDir = Join-Path $Repo "dist\SlimeFinder" }
elseif (-not [System.IO.Path]::IsPathRooted($PayloadDir)) { $PayloadDir = Join-Path $Repo $PayloadDir }
$payloadChecks = $true
if (-not (Test-Path $PayloadDir)) {
    Skip "payload" "payload directory" "not found: $PayloadDir (packaging has not run; static-only mode)"
    $payloadChecks = $false
}
if ($payloadChecks) {
    $PayloadDir = (Resolve-Path $PayloadDir).Path
    Write-Host "payload: $PayloadDir"
    $isQmlPayload = Test-Path (Join-Path $PayloadDir "SlimeFinderQml.exe")
    if ($isQmlPayload) {
        $requiredGroups = @(
            @{ Name = "QML executables"; Files = @("SlimeFinder.exe", "SlimeFinderQml.exe") },
            @{ Name = "Qt runtime DLLs (QML)"; Files = @("Qt6Core.dll", "Qt6Gui.dll", "Qt6Network.dll", "Qt6Qml.dll", "Qt6Quick.dll", "Qt6QuickControls2.dll", "Qt6Svg.dll") },
            @{ Name = "Qt platform plugins"; Files = @("platforms\qwindows.dll", "platforms\qoffscreen.dll", "platforms\qminimal.dll") },
            @{ Name = "QML runtime modules"; Files = @("qml\QtQuick\qmldir", "SlimeFinder\qmldir") },
            @{ Name = "app-local MSVC runtime (required)"; Files = @("vcruntime140.dll", "vcruntime140_1.dll", "msvcp140.dll", "concrt140.dll") },
            @{ Name = "i18n language packs"; Files = @("assets\i18n\zh-CN.json", "assets\i18n\zh-TW.json", "assets\i18n\en-US.json") },
            @{ Name = "help pages"; Files = @("assets\help\tutorial-zh-CN.html", "assets\help\tutorial-zh-TW.html", "assets\help\tutorial-en-US.html") },
            @{ Name = "QML translations"; Files = @("assets\i18n\qml-en-US.json", "assets\i18n\qml-zh-TW.json") },
            @{ Name = "bundled CJK font"; Files = @("assets\fonts\NotoSansSC-Medium.otf", "assets\fonts\OFL.txt") },
            @{ Name = "Bedrock prescan seed table"; Files = @("assets\prescan\bedrock_fullmap.seeds") },
            @{ Name = "release metadata"; Files = @("build_date.txt") }
        )
        Pass "payload" "QML package detected" "validating QML package (translations/font, no per-language config files required)"
    } else {
        $requiredGroups = @(
            @{ Name = "core executables"; Files = @("SlimeFinder.exe", "slime_tests.exe", "slime_ocl_probe.exe", "slime_kernel_tests.exe", "slime_bedrock_biome_query.exe") },
            @{ Name = "Qt runtime DLLs"; Files = @("Qt6Core.dll", "Qt6Gui.dll", "Qt6Widgets.dll", "Qt6Network.dll") },
            @{ Name = "Qt platform plugins"; Files = @("platforms\qwindows.dll", "platforms\qoffscreen.dll", "platforms\qminimal.dll") },
            @{ Name = "app-local MSVC runtime (required)"; Files = @("vcruntime140.dll", "vcruntime140_1.dll", "msvcp140.dll", "vcomp140.dll") },
            @{ Name = "i18n language packs"; Files = @("assets\i18n\zh-CN.json", "assets\i18n\zh-TW.json", "assets\i18n\en-US.json") },
            @{ Name = "help pages"; Files = @("assets\help\tutorial-zh-CN.html", "assets\help\tutorial-zh-TW.html", "assets\help\tutorial-en-US.html") },
            @{ Name = "Bedrock prescan seed table"; Files = @("assets\prescan\bedrock_fullmap.seeds") },
            @{ Name = "per-language default configs"; Files = @("config.zh.json", "config.zh-TW.json", "config.en.json") },
            @{ Name = "release metadata"; Files = @("build_date.txt") }
        )
    }
    foreach ($g in $requiredGroups) {
        $missing = @()
        foreach ($rel in $g.Files) {
            if (-not (Test-Path (Join-Path $PayloadDir $rel))) { $missing += $rel }
        }
        if ($missing.Count -eq 0) {
            Pass "payload" $g.Name ("all present: " + ($g.Files -join ", "))
        } else {
            Fail "payload" $g.Name ("missing: " + ($missing -join ", "))
        }
    }
    # Optional app-local extras: report which one of the full runner list is missing.
    $optionalRuntimes = @("msvcp140_1.dll", "msvcp140_2.dll", "msvcp140_atomic_wait.dll",
                          "msvcp140_codecvt_ids.dll", "vcruntime140_threads.dll", "concrt140.dll")
    $missingOptional = @()
    foreach ($dll in $optionalRuntimes) {
        if (-not (Test-Path (Join-Path $PayloadDir $dll))) { $missingOptional += $dll }
    }
    if ($missingOptional.Count -eq 0) {
        Pass "payload" "app-local MSVC runtime (full set)" "all package_release runtime DLLs present"
    } else {
        Warn "payload" "app-local MSVC runtime (full set)" ("not deployed: " + ($missingOptional -join ", ") + " (package_release.ps1 warning path)")
    }
    if (Test-Path (Join-Path $PayloadDir "OpenCL.dll")) {
        Pass "payload" "app-local OpenCL loader" "OpenCL.dll present"
    } else {
        Pass "payload" "OpenCL loader" "not bundled by design (app loads system OpenCL.dll at runtime; optional)"
    }

    # Forbidden runtime leftovers (config/cache/logs/crash dumps/timing/state markers).
    if (Test-Path (Join-Path $PayloadDir "config.json")) {
        Fail "payload" "no user config.json in Setup payload" "payload contains config.json; Setup would overwrite existing user settings on /UPDATE=1 (build_setup_release.ps1 removes it before makensis)"
    } else {
        Pass "payload" "no user config.json in Setup payload"
    }
    $forbiddenPatterns = @("*.slimecache", "*.cache", "*.legacy", "*.log", "*.dmp",
                           "slime_cache.migrated*", "gpu_session.flag",
                           "timing_samples.tsv", "timing_calibration.tsv", "timing_predictions.tsv",
                           "config.json.legacy")
    $forbiddenHits = @()
    foreach ($pat in $forbiddenPatterns) {
        $hits = Get-ChildItem -Path $PayloadDir -Recurse -File -Filter $pat -ErrorAction SilentlyContinue
        foreach ($h in $hits) { $forbiddenHits += $h.FullName }
    }
    if ($forbiddenHits.Count -eq 0) {
        Pass "payload" "no runtime leftovers" "no config/cache/log/crash/timing/state files"
    } else {
        Fail "payload" "no runtime leftovers" ("found: " + (($forbiddenHits | Select-Object -First 12) -join ", "))
    }
    foreach ($runtimeDir in @("logs", "crashes", "cache", "prescan_cache", "selftest_logs")) {
        $dirPath = Join-Path $PayloadDir $runtimeDir
        if (Test-Path $dirPath) {
            $files = Get-ChildItem -Path $dirPath -Recurse -File -ErrorAction SilentlyContinue
            if ($files.Count -gt 0) {
                Fail "payload" "empty runtime directory ($runtimeDir)" ("contains " + $files.Count + " file(s)")
            } else {
                Pass "payload" "empty runtime directory ($runtimeDir)" "exists but empty"
            }
        }
    }

    # Per-language default configs: valid JSON, right version, GPU off, sane cache budget.
    foreach ($pair in @(@("config.zh.json", "zh"), @("config.zh-TW.json", "zh-TW"), @("config.en.json", "en"))) {
        $cfgFile = $pair[0]
        $lang = $pair[1]
        $p = Join-Path $PayloadDir $cfgFile
        if (-not (Test-Path $p)) { continue }
        try {
            $cfg = Read-AnyText $p | ConvertFrom-Json
            $ok = ($cfg.version -eq "v$expected") -and ($cfg.gpu.enabled -eq $false) -and
                  ($cfg.settings.language -eq $lang) -and ($cfg.cache.maxSizeMB -gt 0)
            if ($ok) {
                Pass "payload" "default config $cfgFile" "version=v$expected language=$lang gpu=off cache=$($cfg.cache.maxSizeMB)MB"
            } else {
                Fail "payload" "default config $cfgFile" "version=$($cfg.version) language=$($cfg.settings.language) gpu=$($cfg.gpu.enabled) cache=$($cfg.cache.maxSizeMB)"
            }
        } catch {
            Fail "payload" "default config $cfgFile" "invalid JSON: $($_.Exception.Message)"
        }
    }
    if (Test-Path (Join-Path $PayloadDir "build_date.txt")) {
        $dateText = (Read-AnyText (Join-Path $PayloadDir "build_date.txt")).Trim()
        if ($dateText -match '^[0-9]{4}-[0-9]{2}-[0-9]{2}$') {
            Pass "payload" "build_date.txt" $dateText
        } else {
            Fail "payload" "build_date.txt" "not ISO date: '$dateText'"
        }
    }
    $totalBytes = (Get-ChildItem -Path $PayloadDir -Recurse -File -ErrorAction SilentlyContinue | Measure-Object -Property Length -Sum).Sum
    if ($totalBytes -ge (10 * 1024 * 1024)) {
        Pass "payload" "payload size" ("{0:N0} bytes" -f $totalBytes)
    } else {
        Fail "payload" "payload size" ("{0:N0} bytes (< 10 MB, suspicious)" -f $totalBytes)
    }
}

# ---------------------------------------------------------------- 4) Setup.exe sanity (optional)
if ([string]::IsNullOrWhiteSpace($SetupPath)) {
    $SetupPath = Join-Path $Repo ("dist\SlimeFinder-{0}-Setup.exe" -f $expected)
}
elseif (-not [System.IO.Path]::IsPathRooted($SetupPath)) {
    $SetupPath = Join-Path $Repo $SetupPath
}
if (-not (Test-Path $SetupPath)) {
    Skip "setup" "Setup.exe" "not found: $SetupPath (not packaged; static-only mode)"
} else {
    $setupItem = Get-Item $SetupPath
    if ($setupItem.Name -ne ("SlimeFinder-{0}-Setup.exe" -f $expected)) {
        Fail "setup" "Setup file name" "$($setupItem.Name) != SlimeFinder-$expected-Setup.exe"
    } else {
        Pass "setup" "Setup file name" $setupItem.Name
    }
    if ($setupItem.Length -ge (10 * 1024 * 1024)) {
        Pass "setup" "Setup size" ("{0:N0} bytes" -f $setupItem.Length)
    } else {
        Fail "setup" "Setup size" ("{0:N0} bytes (< 10 MB, suspicious)" -f $setupItem.Length)
    }
    $setupVi = $setupItem.VersionInfo
    if (($setupVi.FileVersion -like "$expected*") -and ($setupVi.ProductVersion -like "$expected*")) {
        Pass "setup" "Setup VERSIONINFO" "FileVersion=$($setupVi.FileVersion) ProductVersion=$($setupVi.ProductVersion)"
    } else {
        Warn "setup" "Setup VERSIONINFO" "FileVersion='$($setupVi.FileVersion)' ProductVersion='$($setupVi.ProductVersion)' (add VIProductVersion to install.nsi; uninstall registry DisplayVersion is still correct)"
    }
    Pass "setup" "Setup SHA256" (Get-FileHash $SetupPath -Algorithm SHA256).Hash
}

# ---------------------------------------------------------------- summary
Write-Host ""
Write-Host "== summary ==" -ForegroundColor Cyan
$script:results | Format-Table -AutoSize
$hardFail = $script:failCount
if ($Strict) { $hardFail += $script:warnCount }
Write-Host ("total={0} pass={1} warn={2} fail={3} skip={4} strict={5}" -f $script:results.Count,
    ($script:results | Where-Object { $_.Level -eq "PASS" } | Measure-Object).Count,
    $script:warnCount, $script:failCount, $script:skipCount, $(if ($Strict) { "on" } else { "off" }))
if ($hardFail -eq 0) {
    Write-Host "STATIC PACKAGE VERIFY OK" -ForegroundColor Green
    exit 0
}
Write-Host "STATIC PACKAGE VERIFY FAILED" -ForegroundColor Red
exit 1
