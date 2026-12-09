$ErrorActionPreference = "Stop"

$exe = "D:\pycharm\WatchKey-Windows\Experiments\Session0BtProbe\build-x64\WatchKeySession0BtProbe.exe"
$svcName = "WatchKeySession0BtProbe"
$logPath = "C:\ProgramData\WatchKey\session0-bt-probe.log"

$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) {
    Write-Error "Not running as Administrator. Please run this script from an elevated PowerShell."
    exit 5
}

if (Test-Path -LiteralPath $logPath) {
    Remove-Item -LiteralPath $logPath -Force
}

& sc.exe delete $svcName 2>$null | Out-Null
Start-Sleep -Milliseconds 300

& sc.exe create $svcName binPath= "`"$exe`"" start= demand obj= LocalSystem | Out-Host
if ($LASTEXITCODE -ne 0) { throw "sc create failed: $LASTEXITCODE" }

try {
    & sc.exe start $svcName | Out-Host
    # Wait up to 20s for the one-shot probe service to finish
    for ($i = 0; $i -lt 40; $i++) {
        Start-Sleep -Milliseconds 500
        $svc = Get-Service -Name $svcName -ErrorAction SilentlyContinue
        if ($svc -and $svc.Status -eq "Stopped") {
            break
        }
    }
} finally {
    & sc.exe stop $svcName 2>$null | Out-Null
    Start-Sleep -Milliseconds 300
    & sc.exe delete $svcName | Out-Host
}

Write-Output "===== Session 0 Probe Log ====="
if (Test-Path -LiteralPath $logPath) {
    Get-Content -LiteralPath $logPath
} else {
    Write-Warning "Log file not found: $logPath"
}
