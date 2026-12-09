<#
.SYNOPSIS
    Cleanly unregister WatchKey Zero-Credential Provider DLL.
#>
$ErrorActionPreference = "Stop"

$clsid = "{9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}"

$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
$principal = New-Object Security.Principal.WindowsPrincipal($identity)
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw "Administrator privileges are required."
}

$cpKey = "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\$clsid"
$clsidKey = "HKLM:\SOFTWARE\Classes\CLSID\$clsid"

if (Test-Path -LiteralPath $cpKey) {
    Remove-Item -LiteralPath $cpKey -Recurse -Force
    Write-Output "Removed: $cpKey"
}

if (Test-Path -LiteralPath $clsidKey) {
    Remove-Item -LiteralPath $clsidKey -Recurse -Force
    Write-Output "Removed: $clsidKey"
}

Write-Output "WatchKey Zero-Credential Provider unregistered. Built-in Windows PIN/Password providers are untouched."
