<#
.SYNOPSIS
    Stop and remove Stage 2 Mock Auth Service + unregister WatchKeyStage2Provider.dll.
#>
$ErrorActionPreference = "Stop"

$svcName = "WatchKeyMockAuth"
$existing = Get-Service -Name $svcName -ErrorAction SilentlyContinue
if ($existing) {
    if ($existing.Status -ne "Stopped") {
        Stop-Service -Name $svcName -Force
    }
    & sc.exe delete $svcName | Out-Null
}

$clsid = "{9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}"
foreach ($k in @(
    "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Authentication\Credential Providers\$clsid",
    "HKLM:\SOFTWARE\Classes\CLSID\$clsid"
)) {
    if (Test-Path -LiteralPath $k) {
        Remove-Item -LiteralPath $k -Recurse -Force
    }
}

Write-Output "Stage 2 service and Credential Provider unregistered cleanly."
