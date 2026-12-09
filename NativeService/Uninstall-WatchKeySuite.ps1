<#
.SYNOPSIS
    One-click clean uninstall of WatchKey Native Suite (service + Credential Provider).
    Never modifies any built-in Windows Credential Providers.
#>
param(
    [switch]$PurgeData
)

$ErrorActionPreference = "Stop"

$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) {
    throw "Please run this script from an elevated (Administrator) PowerShell."
}

# 1. Remove Credential Provider registration (WatchKey CLSID only)
$clsid = "{9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}"
$cpKey = "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\$clsid"
$clsidKey = "HKLM:\SOFTWARE\Classes\CLSID\$clsid"

if (Test-Path -LiteralPath $cpKey) {
    Remove-Item -LiteralPath $cpKey -Recurse -Force
    Write-Output "[OK] Removed Credential Provider key: $cpKey"
}
if (Test-Path -LiteralPath $clsidKey) {
    Remove-Item -LiteralPath $clsidKey -Recurse -Force
    Write-Output "[OK] Removed CLSID key: $clsidKey"
}

# 2. Stop & delete services
foreach ($svcName in @("WatchKeyService", "WatchKeyMockAuth")) {
    $s = Get-Service -Name $svcName -ErrorAction SilentlyContinue
    if ($s) {
        if ($s.Status -ne "Stopped") {
            Stop-Service -Name $svcName -Force -ErrorAction SilentlyContinue
        }
        & sc.exe delete $svcName | Out-Host
        Start-Sleep -Milliseconds 400
    }
}

# 3. Remove binaries
if (Test-Path -LiteralPath "C:\Program Files\WatchKey") {
    try {
        Remove-Item -LiteralPath "C:\Program Files\WatchKey" -Recurse -Force
        Write-Output "[OK] Removed C:\Program Files\WatchKey"
    } catch {
        Write-Warning "Some files in C:\Program Files\WatchKey are still locked (likely LogonUI holding DLL until next lock/reboot); registration is already cleanly removed."
    }
}

# 4. Optionally purge ProgramData
if ($PurgeData -and (Test-Path -LiteralPath "C:\ProgramData\WatchKey")) {
    Remove-Item -LiteralPath "C:\ProgramData\WatchKey" -Recurse -Force
    Write-Output "[OK] Purged C:\ProgramData\WatchKey"
}

Write-Output "[OK] WatchKey Native Suite uninstalled cleanly."
