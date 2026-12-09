<#
.SYNOPSIS
    Install WatchKeyService (Native C++ Session 0 LocalSystem) and harden C:\ProgramData\WatchKey ACLs.
#>
param(
    [string]$WatchBtAddr = "04:24:05:2A:E6:AC",
    [string]$SourceIdPub = "D:\pycharm\WatchKey-Windows\watchkey_public_key.der",
    [int]$AutoLock = 0
)

$ErrorActionPreference = "Stop"

$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) {
    throw "Please run this script from an elevated (Administrator) PowerShell."
}

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$buildDir = Join-Path $scriptDir "build-x64"
$svcSrc = Join-Path $buildDir "WatchKeyService.exe"
$cliSrc = Join-Path $buildDir "WatchKeyVaultCli.exe"

if (-not (Test-Path -LiteralPath $svcSrc) -or -not (Test-Path -LiteralPath $cliSrc)) {
    throw "Binaries not found in $buildDir. Run Build-Native.ps1 first."
}

$installDir = "C:\Program Files\WatchKey"
$dataDir = "C:\ProgramData\WatchKey"
New-Item -ItemType Directory -Path $installDir -Force | Out-Null
New-Item -ItemType Directory -Path $dataDir -Force | Out-Null

# Harden C:\ProgramData\WatchKey so only SYSTEM and Administrators can access it
& icacls.exe $dataDir /inheritance:r /grant:r "SYSTEM:(OI)(CI)F" "Administrators:(OI)(CI)F" | Out-Host

# Stop existing service if present
& sc.exe stop WatchKeyService 2>$null | Out-Null
Start-Sleep -Milliseconds 500
& sc.exe delete WatchKeyService 2>$null | Out-Null
Start-Sleep -Milliseconds 500

Copy-Item -LiteralPath $svcSrc -Destination (Join-Path $installDir "WatchKeyService.exe") -Force
Copy-Item -LiteralPath $cliSrc -Destination (Join-Path $installDir "WatchKeyVaultCli.exe") -Force

if (Test-Path -LiteralPath $SourceIdPub) {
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
retry_cooldown_sec=3
grant_ttl_sec=15
max_rtt_ms=2000
auto_lock=$AutoLock
auto_submit=1
id_pub_path=C:\ProgramData\WatchKey\watchkey_public_key.der
vault_path=C:\ProgramData\WatchKey\vault.bin
"@ | Set-Content -LiteralPath $cfgPath -Encoding ASCII
}

$svcExe = Join-Path $installDir "WatchKeyService.exe"
& sc.exe create WatchKeyService binPath= "`"$svcExe`"" start= auto obj= LocalSystem DisplayName= "WatchKey Native Bluetooth Auth Service" | Out-Host
if ($LASTEXITCODE -ne 0) { throw "sc create WatchKeyService failed" }

& sc.exe failure WatchKeyService reset= 86400 actions= restart/3000/restart/5000/restart/10000 | Out-Host
& sc.exe start WatchKeyService | Out-Host

Write-Output "[OK] WatchKeyService installed and started."
Write-Output "Next steps (if vault.bin not yet created):"
Write-Output "  1) `"$installDir\WatchKeyVaultCli.exe`" enroll --addr $WatchBtAddr"
Write-Output "  2) `"$installDir\WatchKeyVaultCli.exe`" seal --username <YourLocalUsername>"
Write-Output "  3) `"$installDir\WatchKeyVaultCli.exe`" unwrap-test --addr $WatchBtAddr"
