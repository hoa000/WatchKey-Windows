<#
.SYNOPSIS
    End-to-end build script: Native C++ suite + WatchKeyManager GUI + Inno Setup standard installer.
#>
$ErrorActionPreference = "Stop"

$repoRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$nativeDir = Join-Path $repoRoot "NativeService"
$mgrDir = Join-Path $repoRoot "WatchKeyManager"
$distDir = Join-Path $repoRoot "dist"
New-Item -ItemType Directory -Path $distDir -Force | Out-Null

Write-Output "=== [1/3] Building Native C++ binaries (Service, VaultCli, CredentialProvider) ==="
& powershell -ExecutionPolicy Bypass -File (Join-Path $nativeDir "Build-Native.ps1")
if ($LASTEXITCODE -ne 0) { throw "Native C++ build failed" }

Write-Output "=== [2/3] Publishing WatchKeyManager GUI (win-x64 single-file) ==="
$mgrPub = Join-Path $mgrDir "publish"
& dotnet publish (Join-Path $mgrDir "WatchKeyManager.csproj") -c Release -o $mgrPub --nologo
if ($LASTEXITCODE -ne 0) { throw "WatchKeyManager publish failed" }

Write-Output "=== [3/3] Compiling Standard Installer with Inno Setup (ISCC) ==="
$isccCandidates = @(
    (Join-Path $env:LOCALAPPDATA "Programs\Inno Setup 7\ISCC.exe"),
    (Join-Path $env:LOCALAPPDATA "Programs\Inno Setup 6\ISCC.exe"),
    "C:\Program Files\Inno Setup 7\ISCC.exe",
    "C:\Program Files (x86)\Inno Setup 7\ISCC.exe",
    "C:\Program Files (x86)\Inno Setup 6\ISCC.exe",
    "C:\Program Files\Inno Setup 6\ISCC.exe"
)
$iscc = $null
foreach ($c in $isccCandidates) {
    if (Test-Path -LiteralPath $c) { $iscc = $c; break }
}
if (-not $iscc) {
    $cmd = Get-Command iscc.exe -ErrorAction SilentlyContinue
    if ($cmd) { $iscc = $cmd.Source }
}
if (-not $iscc) {
    throw "Inno Setup 6 (ISCC.exe) not found. Install via: winget install JRSoftware.InnoSetup"
}

$issPath = Join-Path $repoRoot "WatchKeySetup.iss"
& $iscc $issPath
if ($LASTEXITCODE -ne 0) { throw "Inno Setup compilation failed" }

$finalSetup = Join-Path $distDir "WatchKeySetup-v1.0.0-win-x64.exe"
Write-Output ""
Write-Output "=========================================="
Write-Output "BUILD SUCCESSFUL (Inno Setup Standard Wizard)!"
Write-Output ("Installer : " + $finalSetup)
Write-Output ("Size (KB) : " + [math]::Round((Get-Item -LiteralPath $finalSetup).Length / 1KB, 1))
Write-Output ("SHA256    : " + (Get-FileHash -Algorithm SHA256 -LiteralPath $finalSetup).Hash)
Write-Output "=========================================="
