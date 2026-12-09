$ErrorActionPreference = "Stop"

$probeDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$windowsRoot = Split-Path -Parent (Split-Path -Parent $probeDir)
$cacheRoot = Join-Path $windowsRoot ".cache"
$sourcePath = Join-Path $probeDir "Program.cs"
$outputPath = Join-Path $probeDir "WinRtForwardProbe.exe"
$frameworkPath = "C:\Windows\Microsoft.NET\Framework64\v4.0.30319"
$cscPath = Join-Path $frameworkPath "csc.exe"
$runtimePath = Join-Path $frameworkPath "System.Runtime.WindowsRuntime.dll"
$contractPath = Join-Path $cacheRoot "sdk-contracts\ref\netstandard2.0"

if (-not (Test-Path -LiteralPath $contractPath)) {
    throw "Missing SDK contracts at $contractPath. Run BleBridge\BootstrapTools.ps1 first."
}

$references = @(
    "/r:System.dll",
    "/r:System.Core.dll",
    "/r:$frameworkPath\System.Runtime.dll",
    "/r:$frameworkPath\System.Runtime.Extensions.dll",
    "/r:$frameworkPath\System.Runtime.Handles.dll",
    "/r:$frameworkPath\System.Runtime.InteropServices.dll",
    "/r:$frameworkPath\System.Runtime.InteropServices.WindowsRuntime.dll",
    "/r:$runtimePath",
    "/r:$contractPath\Windows.WinMD",
    "/r:$contractPath\Windows.Foundation.FoundationContract.winmd",
    "/r:$contractPath\Windows.Foundation.UniversalApiContract.winmd"
)

$arguments = @(
    "/nologo",
    "/target:exe",
    "/platform:x64",
    "/langversion:5",
    "/out:$outputPath"
) + $references + @($sourcePath)

& $cscPath $arguments

if ($LASTEXITCODE -ne 0) {
    throw "WinRtForwardProbe build failed with exit code $LASTEXITCODE"
}

Write-Output "Built: $outputPath"
(Get-FileHash -Algorithm SHA256 -LiteralPath $outputPath).Hash
