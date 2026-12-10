<#
.SYNOPSIS
    Update WatchKeyService.exe, WatchKeyVaultCli.exe, WatchKeyCredentialProvider.dll,
    and WatchKeyManager.exe on the host.
#>
$ErrorActionPreference = "Stop"

$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) {
    throw "Please run this script from an elevated (Administrator) PowerShell."
}

$repoRoot = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$nativeOut = Join-Path $repoRoot "NativeService\build-x64"
$mgrOut = Join-Path $repoRoot "WatchKeyManager\publish"
$installDir = "C:\Program Files\WatchKey"

$svcSrc = Join-Path $nativeOut "WatchKeyService.exe"
$cliSrc = Join-Path $nativeOut "WatchKeyVaultCli.exe"
$cpSrc  = Join-Path $nativeOut "WatchKeyCredentialProvider.dll"
$traySrc = Join-Path $nativeOut "WatchKeyTray.exe"
$mgrSrc = Join-Path $mgrOut "WatchKeyManager.exe"

foreach ($p in @($svcSrc, $cliSrc, $cpSrc, $traySrc, $mgrSrc)) {
    if (-not (Test-Path -LiteralPath $p)) {
        throw "Build artifact not found: $p"
    }
}

foreach ($procName in @("WatchKeyManager", "WatchKeyTray")) {
    if (Get-Process -Name $procName -ErrorAction SilentlyContinue) {
        Stop-Process -Name $procName -Force -ErrorAction SilentlyContinue
        Start-Sleep -Milliseconds 400
    }
}

Write-Output "[1/4] Stopping WatchKeyService..."
& sc.exe stop WatchKeyService 2>$null | Out-Host
for ($i = 0; $i -lt 30; $i++) {
    $s = Get-Service -Name WatchKeyService -ErrorAction SilentlyContinue
    if (-not $s -or $s.Status -eq "Stopped") { break }
    Start-Sleep -Milliseconds 200
}
if (Get-Process -Name WatchKeyService -ErrorAction SilentlyContinue) {
    Write-Output "Old WatchKeyService process still exiting, terminating..."
    Stop-Process -Name WatchKeyService -Force -ErrorAction SilentlyContinue
    Start-Sleep -Milliseconds 800
}

Write-Output "[2/4] Updating WatchKeyService.exe, WatchKeyVaultCli.exe, WatchKeyCredentialProvider.dll, WatchKeyTray.exe, WatchKeyManager.exe..."
Copy-Item -LiteralPath $svcSrc -Destination (Join-Path $installDir "WatchKeyService.exe") -Force
Copy-Item -LiteralPath $cliSrc -Destination (Join-Path $installDir "WatchKeyVaultCli.exe") -Force
Copy-Item -LiteralPath $cpSrc  -Destination (Join-Path $installDir "WatchKeyCredentialProvider.dll") -Force
Copy-Item -LiteralPath $traySrc -Destination (Join-Path $installDir "WatchKeyTray.exe") -Force
Copy-Item -LiteralPath $mgrSrc -Destination (Join-Path $installDir "WatchKeyManager.exe") -Force

Write-Output "[3/4] Configuring bthserv dependency, lightweight C++ tray auto-start task, and starting WatchKeyService..."
& sc.exe config WatchKeyService depend= bthserv | Out-Host
& sc.exe start WatchKeyService | Out-Host
Start-Sleep -Seconds 2

# Register lightweight C++ WatchKeyTray.exe (~1.5 MB RAM) as elevated ONLOGON task
Remove-ItemProperty -Path "HKCU:\Software\Microsoft\Windows\CurrentVersion\Run" -Name "WatchKeyManager" -ErrorAction SilentlyContinue
$trayExe = Join-Path $installDir "WatchKeyTray.exe"
$act = New-ScheduledTaskAction -Execute $trayExe
$trg = New-ScheduledTaskTrigger -AtLogOn -User $env:USERNAME
$pri = New-ScheduledTaskPrincipal -UserId $env:USERNAME -LogonType Interactive -RunLevel Highest
$set = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit (New-TimeSpan -Seconds 0)
Register-ScheduledTask -TaskName "WatchKeyManagerTray" -Action $act -Trigger $trg -Principal $pri -Settings $set -Force | Out-Null

Start-Process -FilePath $trayExe

Write-Output "[4/4] Verification:"
Get-Service -Name WatchKeyService | Format-Table Name, Status -AutoSize
& sc.exe qc WatchKeyService | Select-String "DEPENDENCIES|BINARY_PATH_NAME"
Write-Output "--- Service Log Tail ---"
Get-Content "C:\ProgramData\WatchKey\watchkey-service.log" -Tail 12
Write-Output "--- Status JSON ---"
Get-Content "C:\ProgramData\WatchKey\status.json" -Raw
Write-Output ""
Write-Output "[IMPORTANT] Stage 6 Batch 2 upgraded the vault protocol (PC mutual auth + WKV3 AAD)."
Write-Output "Please open WatchKey Manager -> 'Security' -> click 'Re-pair Watch (enroll)' and then 'Save Computer Password (seal)' once."
