<#
.SYNOPSIS
    Automates test-signing certificate creation, trust store import, driver signing,
    and Windows Test Signing mode for Vortex64 (hwaccess.sys).

.DESCRIPTION
    1. Verifies Administrator privileges.
    2. Creates (or reuses) a self-signed Code Signing certificate in LocalMachine\My.
    3. Installs the public certificate into LocalMachine\Root and LocalMachine\TrustedPublisher.
    4. Locates signtool.exe (Windows Kits 10 / 8.1) and signs hwaccess.sys with SHA-256.
    5. Optionally enables Windows Test Signing mode (bcdedit /set testsigning on) and/or
       installs the kernel service via sc.exe.

.EXAMPLE
    .\scripts\setup_dev_driver.ps1 -DriverPath .\build\bin\hwaccess.sys -EnableTestSigning
#>

[CmdletBinding()]
param(
    [Parameter(Mandatory = $false)]
    [string]$DriverPath = "",

    [Parameter(Mandatory = $false)]
    [string]$CertSubject = "CN=Vortex64 Test Driver Signing",

    [Parameter(Mandatory = $false)]
    [string]$SignToolPath = "",

    [switch]$ForceNewCert,
    [switch]$EnableTestSigning,
    [switch]$InstallService
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

function Assert-Administrator {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = New-Object Security.Principal.WindowsPrincipal($identity)
    if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
        throw "This script must be run from an elevated (Administrator) PowerShell session."
    }
}

function Find-SignTool {
    param([string]$ExplicitPath)

    if ($ExplicitPath -and (Test-Path $ExplicitPath)) {
        return (Resolve-Path $ExplicitPath).Path
    }

    $cmd = Get-Command signtool.exe -ErrorAction SilentlyContinue
    if ($cmd) {
        return $cmd.Source
    }

    $candidates = @()
    $kits10 = "${env:ProgramFiles(x86)}\Windows Kits\10\bin"
    if (Test-Path $kits10) {
        $candidates += Get-ChildItem -Path $kits10 -Recurse -Filter "signtool.exe" -ErrorAction SilentlyContinue |
            Where-Object { $_.FullName -match "\\x64\\signtool\.exe$" } |
            Sort-Object FullName -Descending
    }

    $kits81 = "${env:ProgramFiles(x86)}\Windows Kits\8.1\bin\x64\signtool.exe"
    if (Test-Path $kits81) {
        $candidates += Get-Item $kits81
    }

    if ($candidates.Count -eq 0) {
        throw "signtool.exe not found. Install Windows SDK / WDK or pass -SignToolPath."
    }

    return $candidates[0].FullName
}

function Get-OrCreate-TestCert {
    param(
        [string]$Subject,
        [switch]$ForceRecreate
    )

    $existing = Get-ChildItem -Path "Cert:\LocalMachine\My" |
        Where-Object { $_.Subject -eq $Subject -and $_.HasPrivateKey -and $_.NotAfter -gt (Get-Date).AddDays(7) } |
        Sort-Object NotAfter -Descending |
        Select-Object -First 1

    if ($existing -and -not $ForceRecreate) {
        Write-Host "[OK] Reusing existing test certificate: $($existing.Thumbprint)" -ForegroundColor Green
        return $existing
    }

    Write-Host "[*] Creating self-signed Code Signing certificate ($Subject)..." -ForegroundColor Cyan
    $cert = New-SelfSignedCertificate `
        -Type CodeSigningCert `
        -Subject $Subject `
        -CertStoreLocation "Cert:\LocalMachine\My" `
        -HashAlgorithm SHA256 `
        -KeyLength 2048 `
        -NotAfter (Get-Date).AddYears(3)

    Write-Host "[OK] Created certificate: $($cert.Thumbprint)" -ForegroundColor Green
    return $cert
}

function Install-CertIntoStore {
    param(
        [System.Security.Cryptography.X509Certificates.X509Certificate2]$Cert,
        [string]$StoreName
    )

    $storePath = "Cert:\LocalMachine\$StoreName"
    $already = Get-ChildItem -Path $storePath | Where-Object { $_.Thumbprint -eq $Cert.Thumbprint }
    if ($already) {
        Write-Host "[OK] Certificate already trusted in $storePath" -ForegroundColor Green
        return
    }

    $tempCer = [System.IO.Path]::GetTempFileName() -replace '\.tmp$', '.cer'
    try {
        Export-Certificate -Cert $Cert -FilePath $tempCer -Force | Out-Null
        Import-Certificate -FilePath $tempCer -CertStoreLocation $storePath | Out-Null
        Write-Host "[OK] Imported certificate into $storePath" -ForegroundColor Green
    } finally {
        if (Test-Path $tempCer) {
            Remove-Item $tempCer -Force -ErrorAction SilentlyContinue
        }
    }
}

Assert-Administrator

if ([string]::IsNullOrWhiteSpace($DriverPath)) {
    $DriverPath = Join-Path $PSScriptRoot "..\build\bin\hwaccess.sys"
}

if (-not (Test-Path $DriverPath)) {
    throw "Driver file not found at '$DriverPath'. Build hwaccess.sys first (e.g. 'mingw32-make driver')."
}
$resolvedDriver = (Resolve-Path $DriverPath).Path
$signTool = Find-SignTool -ExplicitPath $SignToolPath
Write-Host "[OK] Using signtool: $signTool" -ForegroundColor Cyan

$cert = Get-OrCreate-TestCert -Subject $CertSubject -ForceRecreate:$ForceNewCert
Install-CertIntoStore -Cert $cert -StoreName "Root"
Install-CertIntoStore -Cert $cert -StoreName "TrustedPublisher"

Write-Host "[*] Signing driver: $resolvedDriver" -ForegroundColor Cyan
& $signTool sign /v /fd SHA256 /sm /s My /sha1 $cert.Thumbprint $resolvedDriver
if ($LASTEXITCODE -ne 0) {
    throw "signtool sign failed with exit code $LASTEXITCODE"
}

Write-Host "[*] Verifying kernel-mode signature..." -ForegroundColor Cyan
& $signTool verify /v /kp $resolvedDriver
if ($LASTEXITCODE -ne 0) {
    Write-Warning "signtool verify /kp reported exit code $LASTEXITCODE (expected for self-signed test certs without cross-cert; checking /pa)."
    & $signTool verify /v /pa $resolvedDriver
    if ($LASTEXITCODE -ne 0) {
        throw "signtool verify /pa failed with exit code $LASTEXITCODE"
    }
}

if ($EnableTestSigning) {
    Write-Host "[*] Enabling Windows Test Signing mode..." -ForegroundColor Cyan
    $secureBoot = $false
    try {
        $secureBoot = Confirm-SecureBootUEFI -ErrorAction SilentlyContinue
    } catch {
        $secureBoot = $false
    }

    if ($secureBoot) {
        Write-Warning "UEFI Secure Boot is ENABLED. Windows will reject 'bcdedit /set testsigning on' until Secure Boot is disabled in BIOS/UEFI."
    }

    & bcdedit.exe /set testsigning on
    if ($LASTEXITCODE -ne 0) {
        throw "bcdedit /set testsigning on failed (exit code $LASTEXITCODE)."
    }
    Write-Host "[!] Test Signing enabled. Reboot Windows before loading the test-signed driver." -ForegroundColor Yellow
}

if ($InstallService) {
    $svcName = "HwAccessDriver"
    Write-Host "[*] Registering kernel service '$svcName'..." -ForegroundColor Cyan
    $existingSvc = Get-Service -Name $svcName -ErrorAction SilentlyContinue
    if ($existingSvc) {
        if ($existingSvc.Status -eq "Running") {
            Stop-Service -Name $svcName -Force
        }
        & sc.exe delete $svcName | Out-Null
        Start-Sleep -Milliseconds 500
    }

    & sc.exe create $svcName type= kernel start= demand binPath= "$resolvedDriver" DisplayName= "Vortex64 Hardware Access Driver"
    if ($LASTEXITCODE -ne 0) {
        throw "sc.exe create failed with exit code $LASTEXITCODE"
    }
    & sc.exe start $svcName
    if ($LASTEXITCODE -ne 0) {
        throw "sc.exe start failed with exit code $LASTEXITCODE (ensure test signing is active and rebooted)."
    }
    Write-Host "[OK] Service '$svcName' is running." -ForegroundColor Green
}

Write-Host "[DONE] Dev driver signing setup complete." -ForegroundColor Green
