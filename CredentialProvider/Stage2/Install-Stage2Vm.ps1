<#
.SYNOPSIS
    Install Stage 2 Mock Auth Service (LocalSystem) + Register WatchKeyStage2Provider.dll in isolated VM.
#>
param(
    [switch]$ConfirmVmEnvironment
)

$ErrorActionPreference = "Stop"

if ($env:COMPUTERNAME -eq "DESKTOP-I2MTS6J") {
    throw "SAFETY BLOCK: Refusing to install Stage 2 CP on development host DESKTOP-I2MTS6J."
}
if (-not $ConfirmVmEnvironment) {
    throw "SAFETY BLOCK: Pass -ConfirmVmEnvironment after verifying VM snapshot and recovery admin account."
}

$stage2Dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$buildDir = Join-Path $stage2Dir "build-x64"
$installDir = "C:\Program Files\WatchKey"
New-Item -ItemType Directory -Path $installDir -Force | Out-Null

# Stop existing mock service if present
$svcName = "WatchKeyMockAuth"
$existing = Get-Service -Name $svcName -ErrorAction SilentlyContinue
if ($existing) {
    if ($existing.Status -ne "Stopped") {
        Stop-Service -Name $svcName -Force
    }
    & sc.exe delete $svcName | Out-Null
    Start-Sleep -Milliseconds 500
}

Copy-Item -LiteralPath (Join-Path $buildDir "WatchKeyMockAuthService.exe") -Destination (Join-Path $installDir "WatchKeyMockAuthService.exe") -Force
Copy-Item -LiteralPath (Join-Path $buildDir "WatchKeyGrantTool.exe") -Destination (Join-Path $installDir "WatchKeyGrantTool.exe") -Force
Copy-Item -LiteralPath (Join-Path $buildDir "WatchKeyStage2Provider.dll") -Destination (Join-Path $installDir "WatchKeyStage2Provider.dll") -Force

$svcBin = "`"$installDir\WatchKeyMockAuthService.exe`""
& sc.exe create $svcName binPath= $svcBin start= auto obj= LocalSystem DisplayName= "WatchKey Stage 2 Mock Auth Service" | Out-Null
Start-Service -Name $svcName

$clsid = "{9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}"
$friendlyName = "WatchKey Stage 2 Credential Provider (VM MVP)"
$targetDll = Join-Path $installDir "WatchKeyStage2Provider.dll"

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

Write-Output "Stage 2 installed and started:"
Write-Output ("  Service : " + (Get-Service -Name $svcName).Status)
Write-Output ("  DLL     : " + $targetDll)
Write-Output ("  Tool    : " + (Join-Path $installDir "WatchKeyGrantTool.exe"))
