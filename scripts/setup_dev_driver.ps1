param(
    [switch]$EnableTestSigning
)

$ErrorActionPreference = "Stop"

$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator
)
if (-not $isAdmin) {
    Write-Host "[ERR] Run this script as Administrator." -ForegroundColor Red
    exit 1
}

$repoRoot = Split-Path -Parent $PSScriptRoot
$driverPath = Join-Path $repoRoot "build\bin\hwaccess.sys"

if (Test-Path $driverPath) {
    $sig = Get-AuthenticodeSignature $driverPath
    if ($sig.SignerCertificate) {
        $cert = $sig.SignerCertificate
        foreach ($storeLoc in @("Cert:\LocalMachine\Root", "Cert:\LocalMachine\TrustedPublisher")) {
            $store = Get-Item $storeLoc
            $store.Open("ReadWrite")
            if (-not ($store.Certificates | Where-Object { $_.Thumbprint -eq $cert.Thumbprint })) {
                $store.Add($cert)
                Write-Host "[OK] Added driver certificate to $storeLoc" -ForegroundColor Green
            }
            $store.Close()
        }
    }
}

if ($EnableTestSigning) {
    Write-Host "Enabling testsigning via bcdedit..."
    & bcdedit /set testsigning on
    if ($LASTEXITCODE -ne 0) {
        Write-Host "[WARN] bcdedit /set testsigning on failed (Secure Boot may be enabled in BIOS/UEFI)." -ForegroundColor Yellow
        exit $LASTEXITCODE
    }
    Write-Host "[OK] testsigning enabled. Please reboot your PC to apply." -ForegroundColor Green
}
