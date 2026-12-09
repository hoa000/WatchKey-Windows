<#
.SYNOPSIS
    Uninstall WatchKeyService cleanly.
#>
param(
    [switch]$PurgeData
)

$ErrorActionPreference = "Stop"

$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) {
    throw "Please run this script from an elevated (Administrator) PowerShell."
}

& sc.exe stop WatchKeyService 2>$null | Out-Null
Start-Sleep -Milliseconds 500
& sc.exe delete WatchKeyService 2>$null | Out-Null

if (Test-Path -LiteralPath "C:\Program Files\WatchKey") {
    Remove-Item -LiteralPath "C:\Program Files\WatchKey" -Recurse -Force -ErrorAction SilentlyContinue
}

if ($PurgeData -and (Test-Path -LiteralPath "C:\ProgramData\WatchKey")) {
    Remove-Item -LiteralPath "C:\ProgramData\WatchKey" -Recurse -Force -ErrorAction SilentlyContinue
}

Write-Output "[OK] WatchKeyService uninstalled."
