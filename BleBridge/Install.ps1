$ErrorActionPreference = "Stop"

$projectRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$windowsRoot = Split-Path -Parent $projectRoot
$cacheRoot = Join-Path $windowsRoot ".cache"
$manifestPath = Join-Path $projectRoot "AppxManifest.xml"
$stagingPath = Join-Path $projectRoot ".build\package"
$packagePath = Join-Path $projectRoot ".build\WatchKey.BleBridge.msix"
$certificatePath = Join-Path $projectRoot ".build\WatchKeyDev.cer"
$makeAppxPath = Join-Path $cacheRoot "sdk-buildtools\bin\10.0.26100.0\x64\makeappx.exe"
$signToolPath = Join-Path $cacheRoot "sdk-buildtools\bin\10.0.26100.0\x64\signtool.exe"

& (Join-Path $projectRoot "Build.ps1")

if (Test-Path -LiteralPath $stagingPath) {
    $resolvedProject = (Resolve-Path -LiteralPath $projectRoot).Path
    $resolvedStaging = (Resolve-Path -LiteralPath $stagingPath).Path

    if (-not $resolvedStaging.StartsWith(
        $resolvedProject + [IO.Path]::DirectorySeparatorChar,
        [StringComparison]::OrdinalIgnoreCase
    )) {
        throw "Unsafe staging path: $resolvedStaging"
    }

    Remove-Item -LiteralPath $resolvedStaging -Recurse -Force
}

New-Item -ItemType Directory -Path $stagingPath -Force | Out-Null
New-Item -ItemType Directory -Path (Join-Path $stagingPath "Assets") -Force |
    Out-Null

Copy-Item -LiteralPath $manifestPath -Destination $stagingPath
Copy-Item -LiteralPath (Join-Path $projectRoot "WatchKey.BleBridge.exe") `
    -Destination $stagingPath
Copy-Item -Path (Join-Path $projectRoot "Assets\*") `
    -Destination (Join-Path $stagingPath "Assets")

& $makeAppxPath pack /d $stagingPath /p $packagePath /o

if ($LASTEXITCODE -ne 0) {
    throw "MakeAppx failed with exit code $LASTEXITCODE"
}

$certificate = Get-ChildItem Cert:\CurrentUser\My |
    Where-Object {
        $_.Subject -eq "CN=WatchKeyDev" -and
        $_.HasPrivateKey -and
        $_.NotAfter -gt (Get-Date)
    } |
    Sort-Object NotAfter -Descending |
    Select-Object -First 1

if (-not $certificate) {
    $certificate = New-SelfSignedCertificate `
        -Type CodeSigningCert `
        -Subject "CN=WatchKeyDev" `
        -FriendlyName "WatchKey Development Code Signing" `
        -CertStoreLocation "Cert:\CurrentUser\My" `
        -KeyAlgorithm RSA `
        -KeyLength 2048 `
        -HashAlgorithm SHA256
}

Export-Certificate -Cert $certificate -FilePath $certificatePath -Force |
    Out-Null

Import-Certificate `
    -FilePath $certificatePath `
    -CertStoreLocation "Cert:\LocalMachine\TrustedPeople" `
    -ErrorAction SilentlyContinue |
    Out-Null

$trustedRoot = Get-ChildItem Cert:\LocalMachine\Root |
    Where-Object Thumbprint -eq $certificate.Thumbprint |
    Select-Object -First 1

if (-not $trustedRoot) {
    Import-Certificate `
        -FilePath $certificatePath `
        -CertStoreLocation "Cert:\LocalMachine\Root"
}

& $signToolPath sign `
    /sha1 $certificate.Thumbprint `
    /fd SHA256 `
    /a `
    $packagePath

if ($LASTEXITCODE -ne 0) {
    throw "SignTool failed with exit code $LASTEXITCODE"
}

$existing = Get-AppxPackage -Name "WatchKey.BleBridge" -ErrorAction SilentlyContinue

if ($existing) {
    Remove-AppxPackage -Package $existing.PackageFullName
}

Add-AppxPackage -Path $packagePath

$package = Get-AppxPackage -Name "WatchKey.BleBridge" |
    Select-Object -First 1

if (-not $package) {
    throw "WatchKey.BleBridge package registration failed"
}

Write-Output "PackageFamilyName=$($package.PackageFamilyName)"
Write-Output "InstallLocation=$($package.InstallLocation)"
Write-Output "PackagePath=$packagePath"
