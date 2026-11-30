param(
    [Parameter(Mandatory = $true)][string[]]$Files,
    [string]$Thumbprint = "",
    [string]$PfxPath = "",
    [string]$PfxPassword = "",
    [string]$TimestampUrl = "",
    [string]$OutInfo = "",
    [string]$Repo = ""
)

# sign_release.ps1 - offline Authenticode signing for SlimeFinder release artifacts.
#
# Recommended: keep the private key in the Windows certificate store backed by a
# USB token/HSM, pass -Thumbprint. For fully air-gapped machines, pass -PfxPath
# (never commit .pfx/private keys to the repository).
#
# Timestamping (-TimestampUrl) is the only step that needs network access and is
# optional at signing time; verification of an already timestamped signature works
# offline (Windows caches the roots/CRLs). Official releases should be timestamped.
#
# Exit code: 0 = all files signed and verified, 1 = failure.

$ErrorActionPreference = "Stop"

function Find-SignTool {
    $cmd = Get-Command signtool.exe -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    $kits = @(
        "D:\Windows Kits\10\bin",
        "C:\Program Files (x86)\Windows Kits\10\bin",
        "C:\Program Files\Windows Kits\10\bin"
    )
    $found = @()
    foreach ($root in $kits) {
        if (-not (Test-Path $root)) { continue }
        $found += Get-ChildItem -Path $root -Recurse -Filter signtool.exe -ErrorAction SilentlyContinue |
                  Where-Object { $_.FullName -match '\\x64\\signtool\.exe$' }
    }
    if ($found.Count -gt 0) {
        return ($found | Sort-Object FullName -Descending | Select-Object -First 1).FullName
    }
    return ""
}

$signtool = Find-SignTool
if ([string]::IsNullOrWhiteSpace($signtool)) {
    Write-Host "FAIL: signtool.exe not found (install Windows SDK or add it to PATH)." -ForegroundColor Red
    exit 1
}
if ([string]::IsNullOrWhiteSpace($Thumbprint) -and [string]::IsNullOrWhiteSpace($PfxPath)) {
    Write-Host "FAIL: provide -Thumbprint (cert store/HSM) or -PfxPath (offline PFX)." -ForegroundColor Red
    exit 1
}

$signArgs = @("sign", "/fd", "SHA256", "/td", "SHA256")
if (-not [string]::IsNullOrWhiteSpace($TimestampUrl)) {
    $signArgs += @("/tr", $TimestampUrl)
} else {
    Write-Host "WARN: no -TimestampUrl; signature will expire with the certificate." -ForegroundColor Yellow
}
if (-not [string]::IsNullOrWhiteSpace($Thumbprint)) {
    $signArgs += @("/sha1", ($Thumbprint -replace '[^0-9a-fA-F]', ''))
} else {
    $signArgs += @("/f", $PfxPath)
    if (-not [string]::IsNullOrWhiteSpace($PfxPassword)) { $signArgs += @("/p", $PfxPassword) }
}

$infoLines = @()
$infoLines += "# SlimeFinder Authenticode signing record"
$infoLines += ("timestamp=" + (Get-Date).ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ssZ"))
$infoLines += ("signtool=" + $signtool)
$infoLines += ""

$failed = 0
foreach ($file in $Files) {
    if (-not (Test-Path -LiteralPath $file)) {
        Write-Host ("FAIL: file not found: " + $file) -ForegroundColor Red
        $failed++
        continue
    }
    $item = Get-Item -LiteralPath $file
    $hashBefore = (Get-FileHash -LiteralPath $item.FullName -Algorithm SHA256).Hash
    Write-Host ("signing: " + $item.Name) -ForegroundColor Cyan
    & $signtool @signArgs $item.FullName
    if ($LASTEXITCODE -ne 0) {
        Write-Host ("FAIL: signtool exit=" + $LASTEXITCODE + " for " + $item.Name) -ForegroundColor Red
        $failed++
        continue
    }
    $hashAfter = (Get-FileHash -LiteralPath $item.FullName -Algorithm SHA256).Hash
    $sig = Get-AuthenticodeSignature -LiteralPath $item.FullName
    $ok = ($sig.Status -eq "Valid")
    $subject = if ($sig.SignerCertificate) { [string]$sig.SignerCertificate.Subject } else { "" }
    $thumb = if ($sig.SignerCertificate) { [string]$sig.SignerCertificate.Thumbprint } else { "" }
    $status = if ($ok) { "PASS" } else { "FAIL" }
    if (-not $ok) { $failed++ }
    $color = if ($ok) { "Green" } else { "Red" }
    Write-Host ("[{0}] {1} status={2} signer={3}" -f $status, $item.Name, $sig.Status, $subject) -ForegroundColor $color
    $infoLines += ("file=" + $item.Name)
    $infoLines += ("sha256_before=" + $hashBefore)
    $infoLines += ("sha256_after=" + $hashAfter)
    $infoLines += ("signature_status=" + $sig.Status)
    $infoLines += ("signer_subject=" + $subject)
    $infoLines += ("signer_thumbprint=" + $thumb)
    $infoLines += ""
}

if (-not [string]::IsNullOrWhiteSpace($OutInfo)) {
    Set-Content -LiteralPath $OutInfo -Value ($infoLines -join "`r`n") -Encoding UTF8
    Write-Host ("signing record written: " + $OutInfo) -ForegroundColor Cyan
}

if ($failed -gt 0) {
    Write-Host ("SIGNING: FAIL ({0} file(s))" -f $failed) -ForegroundColor Red
    exit 1
}
Write-Host "SIGNING: PASS" -ForegroundColor Green
exit 0
