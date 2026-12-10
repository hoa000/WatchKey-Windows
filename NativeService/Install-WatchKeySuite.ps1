<#
.SYNOPSIS
    Install WatchKey Native Suite (WatchKeyService + WatchKeyVaultCli + optional WatchKeyCredentialProvider.dll).
#>
param(
    [string]$WatchBtAddr = "",
    [string]$SourceIdPub = "",
    [int]$AutoLock = 0,
    [int]$AutoLockIdleSec = 15,
    [int]$PostLockCooldownSec = 5,
    [switch]$InstallCredentialProvider,
    [switch]$ConfirmHostInstall
)

$ErrorActionPreference = "Stop"

$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) {
    throw "Please run this script from an elevated (Administrator) PowerShell."
}

if ($InstallCredentialProvider -and $env:COMPUTERNAME -eq "DESKTOP-I2MTS6J" -and -not $ConfirmHostInstall) {
    throw "SAFETY BLOCK: Installing Credential Provider on development host DESKTOP-I2MTS6J requires -ConfirmHostInstall after creating a System Restore Point and verifying a recovery admin account."
}

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$binDir = Join-Path $scriptDir "build-x64"
if (-not (Test-Path -LiteralPath (Join-Path $binDir "WatchKeyService.exe"))) {
    $binDir = $scriptDir
}

$svcSrc = Join-Path $binDir "WatchKeyService.exe"
$cliSrc = Join-Path $binDir "WatchKeyVaultCli.exe"
$cpSrc  = Join-Path $binDir "WatchKeyCredentialProvider.dll"

if (-not (Test-Path -LiteralPath $svcSrc) -or -not (Test-Path -LiteralPath $cliSrc)) {
    throw "WatchKeyService.exe or WatchKeyVaultCli.exe not found in $binDir."
}
if ($InstallCredentialProvider -and -not (Test-Path -LiteralPath $cpSrc)) {
    throw "WatchKeyCredentialProvider.dll not found in $binDir."
}

$installDir = "C:\Program Files\WatchKey"
$dataDir = "C:\ProgramData\WatchKey"
New-Item -ItemType Directory -Path $installDir -Force | Out-Null
New-Item -ItemType Directory -Path $dataDir -Force | Out-Null

# Harden C:\ProgramData\WatchKey: SYSTEM + Administrators only
& icacls.exe $dataDir /inheritance:r /grant:r "SYSTEM:(OI)(CI)F" "Administrators:(OI)(CI)F" | Out-Host

# Stop & remove legacy Stage 2 service and existing WatchKeyService
foreach ($oldSvc in @("WatchKeyMockAuth", "WatchKeyService")) {
    $s = Get-Service -Name $oldSvc -ErrorAction SilentlyContinue
    if ($s) {
        if ($s.Status -ne "Stopped") {
            Stop-Service -Name $oldSvc -Force -ErrorAction SilentlyContinue
        }
        & sc.exe delete $oldSvc 2>$null | Out-Null
        Start-Sleep -Milliseconds 400
    }
}

Copy-Item -LiteralPath $svcSrc -Destination (Join-Path $installDir "WatchKeyService.exe") -Force
Copy-Item -LiteralPath $cliSrc -Destination (Join-Path $installDir "WatchKeyVaultCli.exe") -Force

if ($SourceIdPub -and (Test-Path -LiteralPath $SourceIdPub)) {
    Copy-Item -LiteralPath $SourceIdPub -Destination (Join-Path $dataDir "watchkey_public_key.der") -Force
}

$cfgPath = Join-Path $dataDir "config.ini"
if (-not (Test-Path -LiteralPath $cfgPath)) {
    @"
[WatchKey]
watch_bt_addr=$WatchBtAddr
near_rssi=-62
preconnect_rssi=-72
far_rssi=-80
near_samples=2
far_samples=4
far_timeout_sec=10
lock_grace_sec=3
auto_lock_idle_sec=$AutoLockIdleSec
post_lock_cooldown_sec=$PostLockCooldownSec
retry_cooldown_sec=3
grant_ttl_sec=15
max_rtt_ms=2000
auto_lock=$AutoLock
auto_submit=1
id_pub_path=C:\ProgramData\WatchKey\watchkey_public_key.der
vault_path=C:\ProgramData\WatchKey\vault.bin
"@ | Set-Content -LiteralPath $cfgPath -Encoding Unicode
}

$svcExe = Join-Path $installDir "WatchKeyService.exe"
& sc.exe create WatchKeyService binPath= "`"$svcExe`"" start= auto depend= bthserv obj= LocalSystem DisplayName= "WatchKey Native Bluetooth Auth Service" | Out-Host
if ($LASTEXITCODE -ne 0) { throw "sc create WatchKeyService failed" }

& sc.exe failure WatchKeyService reset= 86400 actions= restart/3000/restart/5000/restart/10000 | Out-Host
& sc.exe start WatchKeyService | Out-Host

if ($InstallCredentialProvider) {
    $targetDll = Join-Path $installDir "WatchKeyCredentialProvider.dll"
    Copy-Item -LiteralPath $cpSrc -Destination $targetDll -Force

    $clsid = "{9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}"
    $friendlyName = "WatchKey Bluetooth Credential Provider"
    $clsidKey = "HKLM:\SOFTWARE\Classes\CLSID\$clsid"
    $inprocKey = "$clsidKey\InprocServer32"
    $cpKey = "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\$clsid"

    New-Item -Path $clsidKey -Force | Out-Null
    Set-ItemProperty -Path $clsidKey -Name "(Default)" -Value $friendlyName
    New-Item -Path $inprocKey -Force | Out-Null
    Set-ItemProperty -Path $inprocKey -Name "(Default)" -Value $targetDll
    Set-ItemProperty -Path $inprocKey -Name "ThreadingModel" -Value "Apartment"
    New-Item -Path $cpKey -Force | Out-Null
    Set-ItemProperty -Path $cpKey -Name "(Default)" -Value $friendlyName

    Write-Output "[OK] Registered WatchKeyCredentialProvider.dll ($clsid)"
}

Write-Output "[OK] WatchKey Native Suite installation completed."
