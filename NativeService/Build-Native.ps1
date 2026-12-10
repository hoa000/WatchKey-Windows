$ErrorActionPreference = "Stop"

$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$outDir = Join-Path $dir "build-x64"
New-Item -ItemType Directory -Path $outDir -Force | Out-Null

$vcvars = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if (-not (Test-Path -LiteralPath $vcvars)) {
    $vswhere = "C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path -LiteralPath $vswhere) {
        $installPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($installPath) {
            $vcvars = Join-Path $installPath "VC\Auxiliary\Build\vcvars64.bat"
        }
    }
}
if (-not (Test-Path -LiteralPath $vcvars)) {
    throw "MSVC x64 Build Tools not found."
}

$envLines = cmd.exe /c "`"$vcvars`" >nul && set"
foreach ($line in $envLines) {
    $eq = $line.IndexOf('=')
    if ($eq -gt 0) {
        [System.Environment]::SetEnvironmentVariable($line.Substring(0, $eq), $line.Substring($eq + 1), "Process")
    }
}

$commonFlags = @("/nologo", "/utf-8", "/std:c++20", "/O2", "/W4", "/WX", "/EHsc", "/DUNICODE", "/D_UNICODE", "/guard:cf", "/sdl", "/Qspectre")
$linkHardening = @("/MACHINE:X64", "/GUARD:CF", "/DYNAMICBASE", "/NXCOMPAT", "/HIGHENTROPYVA", "/CETCOMPAT")

$targets = @(
    @{
        Name = "WatchKeyVaultCli.exe"
        Src  = (Join-Path $dir "WatchKeyVaultCli.cpp")
        Libs = @("windowsapp.lib", "bcrypt.lib", "crypt32.lib", "advapi32.lib")
    }
)

$svcSrc = Join-Path $dir "WatchKeyService.cpp"
if (Test-Path -LiteralPath $svcSrc) {
    $targets += @{
        Name = "WatchKeyService.exe"
        Src  = $svcSrc
        Libs = @("windowsapp.lib", "bcrypt.lib", "crypt32.lib", "advapi32.lib", "wtsapi32.lib", "user32.lib")
        ExtraLink = @()
    }
}

$traySrc = Join-Path $dir "WatchKeyTray.cpp"
if (Test-Path -LiteralPath $traySrc) {
    $targets += @{
        Name = "WatchKeyTray.exe"
        Src  = $traySrc
        Libs = @("user32.lib", "gdi32.lib", "gdiplus.lib", "shell32.lib", "advapi32.lib")
        ExtraLink = @("/SUBSYSTEM:WINDOWS", "/MANIFEST:EMBED", "/MANIFESTUAC:level='requireAdministrator' uiAccess='false'")
    }
}

foreach ($t in $targets) {
    $exe = Join-Path $outDir $t.Name
    $extra = if ($t.ContainsKey("ExtraLink")) { $t.ExtraLink } else { @() }
    & cl.exe @commonFlags "/Fo$outDir\" "/Fe$exe" $t.Src /link @linkHardening @extra @($t.Libs)
    if ($LASTEXITCODE -ne 0) {
        throw "Build failed for $($t.Name)"
    }
    Write-Output "Built: $exe"
    Write-Output ("SHA256: " + (Get-FileHash -Algorithm SHA256 -LiteralPath $exe).Hash)
}

$cpSrc = Join-Path $dir "WatchKeyCredentialProvider.cpp"
$cpDef = Join-Path $dir "WatchKeyCredentialProvider.def"
if ((Test-Path -LiteralPath $cpSrc) -and (Test-Path -LiteralPath $cpDef)) {
    $cpDll = Join-Path $outDir "WatchKeyCredentialProvider.dll"
    & cl.exe @commonFlags "/LD" "/Fo$outDir\" "/Fe$cpDll" $cpSrc /link "/DEF:$cpDef" @linkHardening `
        ole32.lib uuid.lib advapi32.lib shlwapi.lib secur32.lib bcrypt.lib gdi32.lib
    if ($LASTEXITCODE -ne 0) {
        throw "Build failed for WatchKeyCredentialProvider.dll"
    }
    Write-Output "Built: $cpDll"
    Write-Output ("SHA256: " + (Get-FileHash -Algorithm SHA256 -LiteralPath $cpDll).Hash)
}

$testSrc = Join-Path $dir "WatchKeyCryptoTests.cpp"
if (Test-Path -LiteralPath $testSrc) {
    $testExe = Join-Path $outDir "WatchKeyCryptoTests.exe"
    & cl.exe @commonFlags "/Fo$outDir\" "/Fe$testExe" $testSrc /link @linkHardening bcrypt.lib crypt32.lib advapi32.lib
    if ($LASTEXITCODE -ne 0) {
        throw "Build failed for WatchKeyCryptoTests.exe"
    }
    & $testExe
    if ($LASTEXITCODE -ne 0) {
        throw "WatchKeyCryptoTests failed"
    }
}
