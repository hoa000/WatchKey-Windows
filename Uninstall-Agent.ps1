$ErrorActionPreference = "Stop"

$taskName = "WatchKey Agent"
$task = Get-ScheduledTask -TaskName $taskName -ErrorAction SilentlyContinue

if ($task) {
    Stop-ScheduledTask -TaskName $taskName -ErrorAction SilentlyContinue
    Unregister-ScheduledTask -TaskName $taskName -Confirm:$false
}

$statusFile = Join-Path $env:LOCALAPPDATA "WatchKey\agent-status.json"

if (Test-Path -LiteralPath $statusFile) {
    Remove-Item -LiteralPath $statusFile -Force
}

Write-Output "Removed scheduled task: $taskName"
