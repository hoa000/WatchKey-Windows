<#
.SYNOPSIS
    Zero-dependency emergency removal script for WatchKey Zero-Credential Provider.
.DESCRIPTION
    Can be executed in Normal Mode, Safe Mode, or replicated manually in WinRE cmd.exe:
      reg delete "HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\{9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}" /f
      reg delete "HKLM\SOFTWARE\Classes\CLSID\{9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}" /f
#>
$ErrorActionPreference = "Continue"

$clsid = "{9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}"
$cpReg = "HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\$clsid"
$clsidReg = "HKLM\SOFTWARE\Classes\CLSID\$clsid"

& reg.exe delete $cpReg /f 2>$null | Out-Null
& reg.exe delete $clsidReg /f 2>$null | Out-Null

$targetDll = "C:\Program Files\WatchKey\WatchKeyZeroProvider.dll"
if (Test-Path -LiteralPath $targetDll) {
    Remove-Item -LiteralPath $targetDll -Force -ErrorAction SilentlyContinue
}

Write-Output "Emergency removal completed for $clsid."
Write-Output "If running from WinRE (offline OS hive loaded at HKLM\OFFLINE_SOFTWARE), run:"
Write-Output '  reg delete "HKLM\OFFLINE_SOFTWARE\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\{9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}" /f'
Write-Output '  reg delete "HKLM\OFFLINE_SOFTWARE\Classes\CLSID\{9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}" /f'
