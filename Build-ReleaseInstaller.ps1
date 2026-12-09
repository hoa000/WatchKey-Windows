<#
.SYNOPSIS
    End-to-end build script: Native C++ suite + WatchKeyManager GUI + WatchKeySetup.exe standard installer.
#>
$ErrorActionPreference = "Stop"

$repoRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$nativeDir = Join-Path $repoRoot "NativeService"
$mgrDir = Join-Path $repoRoot "WatchKeyManager"
$instDir = Join-Path $repoRoot "WatchKeyInstaller"
$distDir = Join-Path $repoRoot "dist"
New-Item -ItemType Directory -Path $distDir -Force | Out-Null

Write-Output "=== [1/4] Building Native C++ binaries (Service, VaultCli, CredentialProvider) ==="
& powershell -ExecutionPolicy Bypass -File (Join-Path $nativeDir "Build-Native.ps1")
if ($LASTEXITCODE -ne 0) { throw "Native C++ build failed" }

Write-Output "=== [2/4] Publishing WatchKeyManager GUI (win-x64 single-file) ==="
$mgrPub = Join-Path $mgrDir "publish"
& dotnet publish (Join-Path $mgrDir "WatchKeyManager.csproj") -c Release -o $mgrPub --nologo
if ($LASTEXITCODE -ne 0) { throw "WatchKeyManager publish failed" }

Write-Output "=== [3/4] Packing payload.zip for WatchKeySetup.exe ==="
$stageDir = Join-Path $instDir "payload-stage"
if (Test-Path -LiteralPath $stageDir) { Remove-Item -LiteralPath $stageDir -Recurse -Force }
New-Item -ItemType Directory -Path $stageDir -Force | Out-Null

$filesToPack = @(
    (Join-Path $nativeDir "build-x64\WatchKeyService.exe"),
    (Join-Path $nativeDir "build-x64\WatchKeyVaultCli.exe"),
    (Join-Path $nativeDir "build-x64\WatchKeyCredentialProvider.dll"),
    (Join-Path $mgrPub "WatchKeyManager.exe")
)
$idPub = Join-Path $repoRoot "watchkey_public_key.der"
if (Test-Path -LiteralPath $idPub) {
    $filesToPack += $idPub
}

foreach ($f in $filesToPack) {
    if (-not (Test-Path -LiteralPath $f)) { throw "Missing payload file: $f" }
    Copy-Item -LiteralPath $f -Destination $stageDir -Force
}

$payloadZip = Join-Path $instDir "payload.zip"
if (Test-Path -LiteralPath $payloadZip) { Remove-Item -LiteralPath $payloadZip -Force }
Compress-Archive -Path (Join-Path $stageDir "*") -DestinationPath $payloadZip -CompressionLevel Optimal

Write-Output "=== [4/4] Building WatchKeySetup.exe (standard Windows installer) ==="
$instPub = Join-Path $instDir "publish"
& dotnet publish (Join-Path $instDir "WatchKeyInstaller.csproj") -c Release -o $instPub --nologo
if ($LASTEXITCODE -ne 0) { throw "WatchKeySetup publish failed" }

$finalSetup = Join-Path $distDir "WatchKeySetup-v1.0.0-win-x64.exe"
Copy-Item -LiteralPath (Join-Path $instPub "WatchKeySetup.exe") -Destination $finalSetup -Force

Write-Output ""
Write-Output "=========================================="
Write-Output "BUILD SUCCESSFUL!"
Write-Output ("Installer : " + $finalSetup)
Write-Output ("Size (KB) : " + [math]::Round((Get-Item -LiteralPath $finalSetup).Length / 1KB, 1))
Write-Output ("SHA256    : " + (Get-FileHash -Algorithm SHA256 -LiteralPath $finalSetup).Hash)
Write-Output "=========================================="
