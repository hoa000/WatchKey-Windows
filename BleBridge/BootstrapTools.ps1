$ErrorActionPreference = "Stop"

$projectRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$windowsRoot = Split-Path -Parent $projectRoot
$cacheRoot = Join-Path $windowsRoot ".cache"

$buildToolsVersion = "10.0.26100.4654"
$contractsVersion = "10.0.26100.4654"

$buildToolsArchive = Join-Path $cacheRoot (
    "Microsoft.Windows.SDK.BuildTools.$buildToolsVersion.zip"
)
$contractsArchive = Join-Path $cacheRoot (
    "Microsoft.Windows.SDK.Contracts.$contractsVersion.zip"
)
$buildToolsPath = Join-Path $cacheRoot "sdk-buildtools"
$contractsPath = Join-Path $cacheRoot "sdk-contracts"

New-Item -ItemType Directory -Path $cacheRoot -Force | Out-Null

function Ensure-Package {
    param(
        [string]$Url,
        [string]$ArchivePath,
        [string]$ExtractPath
    )

    if (-not (Test-Path -LiteralPath $ArchivePath)) {
        curl.exe -sSL $Url -o $ArchivePath

        if ($LASTEXITCODE -ne 0) {
            throw "Download failed: $Url"
        }
    }

    if (-not (Test-Path -LiteralPath $ExtractPath)) {
        Expand-Archive `
            -LiteralPath $ArchivePath `
            -DestinationPath $ExtractPath `
            -Force
    }
}

Ensure-Package `
    -Url "https://api.nuget.org/v3-flatcontainer/microsoft.windows.sdk.buildtools/$buildToolsVersion/microsoft.windows.sdk.buildtools.$buildToolsVersion.nupkg" `
    -ArchivePath $buildToolsArchive `
    -ExtractPath $buildToolsPath

Ensure-Package `
    -Url "https://api.nuget.org/v3-flatcontainer/microsoft.windows.sdk.contracts/$contractsVersion/microsoft.windows.sdk.contracts.$contractsVersion.nupkg" `
    -ArchivePath $contractsArchive `
    -ExtractPath $contractsPath

Write-Output "BuildTools: $buildToolsPath"
Write-Output "Contracts: $contractsPath"
