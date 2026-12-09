<#
.SYNOPSIS
    Register WatchKey Zero-Credential Provider DLL in an isolated VM.
.DESCRIPTION
    Safety guards:
    - Refuses to run on the development host (DESKTOP-I2MTS6J).
    - Requires -ConfirmVmEnvironment switch.
    - Installs DLL into admin-only C:\Program Files\WatchKey\.
    - Never filters, wraps, or disables built-in Windows PIN/Password providers.
#>
param(
    [Parameter(Mandatory = $true)]
    [string]$DllPath,

    [switch]$ConfirmVmEnvironment
)

$ErrorActionPreference = "Stop"

$clsid = "{9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}"
$friendlyName = "WatchKey Zero-Credential Provider (MVP)"

if ($env:COMPUTERNAME -eq "DESKTOP-I2MTS6J") {
    throw "SAFETY BLOCK: Refusing to register Credential Provider on development host DESKTOP-I2MTS6J."
}

if (-not $ConfirmVmEnvironment) {
    throw "SAFETY BLOCK: You must pass -ConfirmVmEnvironment after verifying VM snapshot and recovery admin account."
}

$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
$principal = New-Object Security.Principal.WindowsPrincipal($identity)
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw "Administrator privileges are required."
}

if (-not (Test-Path -LiteralPath $DllPath)) {
    throw "DLL not found: $DllPath"
}

$installDir = "C:\Program Files\WatchKey"
$targetDll = Join-Path $installDir "WatchKeyZeroProvider.dll"
New-Item -ItemType Directory -Path $installDir -Force | Out-Null
Copy-Item -LiteralPath $DllPath -Destination $targetDll -Force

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

Write-Output "Registered WatchKey Zero-Credential Provider:"
Write-Output "  CLSID : $clsid"
Write-Output "  DLL   : $targetDll"
Write-Output "  SHA256: $((Get-FileHash -Algorithm SHA256 -LiteralPath $targetDll).Hash)"
