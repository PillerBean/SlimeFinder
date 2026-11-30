param(
    [Parameter(Mandatory = $true)][string]$Path,
    [string]$Sha256File = "",
    [string]$TrustFile = "",
    [string]$ExpectedThumbprint = "",
    [string]$ExpectedSubject = "",
    [switch]$AllowUnsigned
)

# verify_authenticity.ps1 - offline authenticity check for SlimeFinder release artifacts.
# Checks (no network access is performed by this script):
#   1) SHA256 of every artifact against a SHA256SUMS file (if supplied)
#   2) Authenticode signature of .exe/.dll files (Get-AuthenticodeSignature)
#   3) signer thumbprint / subject against -TrustFile JSON or explicit parameters
#
# Exit code: 0 = all checks passed, 1 = at least one check failed.
# Use -AllowUnsigned for local dev builds (unsigned files are reported as WARN).

$ErrorActionPreference = "Stop"
$script:failed = 0
$script:rows = @()

function Add-Row([string]$What, [string]$Result, [string]$Detail) {
    $script:rows += [pscustomobject]@{ Artifact = $What; Result = $Result; Detail = $Detail }
    $color = "Gray"
    if ($Result -eq "PASS") { $color = "Green" }
    elseif ($Result -eq "FAIL") { $color = "Red"; $script:failed++ }
    Write-Host ("[{0}] {1} - {2}" -f $Result, $What, $Detail) -ForegroundColor $color
}

function Get-SumsTable([string]$file) {
    $table = @{}
    if ([string]::IsNullOrWhiteSpace($file)) { return $table }
    if (-not (Test-Path -LiteralPath $file)) { throw "SHA256SUMS file not found: $file" }
    foreach ($line in Get-Content -LiteralPath $file -Encoding UTF8) {
        # package_release.ps1 format: "SHA256  name = <hash>"
        if ($line -match '^\s*SHA256\s+(.+?)\s*=\s*([0-9a-fA-F]{64})\s*$') {
            $table[$Matches[1].Trim()] = $Matches[2].ToLowerInvariant()
        }
    }
    return $table
}

if (-not [string]::IsNullOrWhiteSpace($TrustFile)) {
    if (-not (Test-Path -LiteralPath $TrustFile)) { throw "Trust file not found: $TrustFile" }
    $trust = Get-Content -LiteralPath $TrustFile -Raw -Encoding UTF8 | ConvertFrom-Json
    if ([string]::IsNullOrWhiteSpace($ExpectedThumbprint) -and $trust.thumbprintSha1) {
        $ExpectedThumbprint = [string]$trust.thumbprintSha1
    }
    if ([string]::IsNullOrWhiteSpace($ExpectedSubject) -and $trust.subjectContains) {
        $ExpectedSubject = [string]$trust.subjectContains
    }
    if ([string]::IsNullOrWhiteSpace($Sha256File) -and $trust.sha256sums) {
        $Sha256File = Join-Path (Split-Path -Parent $Path) ([string]$trust.sha256sums)
    }
}

if (-not (Test-Path -LiteralPath $Path)) { throw "artifact path not found: $Path" }

$files = @()
$item = Get-Item -LiteralPath $Path
if ($item.PSIsContainer) {
    $files = @(Get-ChildItem -LiteralPath $Path -Recurse -File -Include *.exe, *.dll, *.zip)
} else {
    $files = @($item)
}
if ($files.Count -eq 0) { throw "no .exe/.dll/.zip artifacts found under: $Path" }

$sums = Get-SumsTable $Sha256File
$expectedThumb = ($ExpectedThumbprint -replace '[^0-9a-fA-F]', '').ToUpperInvariant()

foreach ($f in $files) {
    $name = $f.Name
    $hash = (Get-FileHash -LiteralPath $f.FullName -Algorithm SHA256).Hash.ToLowerInvariant()

    # 1) SHA256 vs manifest
    if ($sums.Count -gt 0) {
        if ($sums.ContainsKey($name)) {
            if ($sums[$name] -eq $hash) {
                Add-Row $name "PASS" ("SHA256 OK " + $hash)
            } else {
                Add-Row $name "FAIL" ("SHA256 mismatch: file=" + $hash + " manifest=" + $sums[$name])
            }
        } else {
            Add-Row $name "WARN" "not listed in SHA256SUMS (hash=" + $hash + ")"
        }
    } else {
        Add-Row $name "INFO" ("SHA256=" + $hash)
    }

    # 2) Authenticode (only PE files)
    if ($f.Extension -ieq ".exe" -or $f.Extension -ieq ".dll") {
        $sig = Get-AuthenticodeSignature -LiteralPath $f.FullName
        if ($sig -and $sig.SignerCertificate) {
            $subject = [string]$sig.SignerCertificate.Subject
            $thumb = ([string]$sig.SignerCertificate.Thumbprint).ToUpperInvariant()
            $valid = ($sig.Status -eq "Valid")
            $detail = "status=" + $sig.Status + "; signer=" + $subject
            if ($expectedThumb -ne "") {
                if ($thumb -eq $expectedThumb) { $detail += "; thumbprint OK" }
                else { $valid = $false; $detail += "; thumbprint MISMATCH (" + $thumb + ")" }
            }
            if (-not [string]::IsNullOrWhiteSpace($ExpectedSubject)) {
                if ($subject -like ("*" + $ExpectedSubject + "*")) { $detail += "; subject OK" }
                else { $valid = $false; $detail += "; subject MISMATCH" }
            }
            if ($valid) { Add-Row $name "PASS" $detail }
            else { Add-Row $name "FAIL" $detail }
        } else {
            $detail = "unsigned"
            if ($sig) { $detail += " (status=" + $sig.Status + ")" }
            if ($expectedThumb -ne "" -or -not [string]::IsNullOrWhiteSpace($ExpectedSubject)) {
                Add-Row $name "FAIL" ($detail + "; expected a signed artifact matching the trust config")
            }
            elseif ($AllowUnsigned) {
                Add-Row $name "WARN" ($detail + "; allowed by -AllowUnsigned")
            }
            else {
                Add-Row $name "FAIL" ($detail + "; official builds must be signed")
            }
        }
    }
    elseif ($f.Extension -ieq ".zip") {
        Add-Row $name "INFO" "zip: SHA256 checked; extract and verify inner .exe/.dll signatures before running"
    }
}

Write-Host ""
if ($script:failed -gt 0) {
    Write-Host ("AUTHENTICITY: FAIL ({0} check(s) failed)" -f $script:failed) -ForegroundColor Red
    exit 1
}
Write-Host "AUTHENTICITY: PASS" -ForegroundColor Green
exit 0
