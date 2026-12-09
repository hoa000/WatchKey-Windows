$ErrorActionPreference = "Stop"

$package = Get-AppxPackage -Name "WatchKey.BleBridge" |
    Select-Object -First 1

if (-not $package) {
    throw "WatchKey.BleBridge is not installed. Run Install.ps1 first."
}

$appId = "WatchKeyBleBridge"
$shellTarget =
    "shell:AppsFolder\" +
    $package.PackageFamilyName +
    "!" +
    $appId

Start-Process -FilePath "explorer.exe" -ArgumentList $shellTarget
