<#
.SYNOPSIS
    Build all Stage 2 Credential Provider MVP binaries (x64) inside the isolated VM.
#>
$ErrorActionPreference = "Stop"

$stage2Dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$outDir = Join-Path $stage2Dir "build-x64"
New-Item -ItemType Directory -Path $outDir -Force | Out-Null

$cl = Get-Command cl.exe -ErrorAction SilentlyContinue
if (-not $cl) {
    $vswhere = "C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe"
    $vcvars = $null
    if (Test-Path -LiteralPath $vswhere) {
        $installPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($installPath) {
            $candidate = Join-Path $installPath "VC\Auxiliary\Build\vcvars64.bat"
            if (Test-Path -LiteralPath $candidate) { $vcvars = $candidate }
        }
    }
    if (-not $vcvars) { throw "MSVC x64 Build Tools not found." }

    Write-Output "Using MSVC environment: $vcvars"
    $envLines = cmd.exe /c "`"$vcvars`" >nul && set"
    foreach ($line in $envLines) {
        $eq = $line.IndexOf('=')
        if ($eq -gt 0) {
            [System.Environment]::SetEnvironmentVariable($line.Substring(0, $eq), $line.Substring($eq + 1), "Process")
        }
    }
}

$commonFlags = @("/nologo", "/utf-8", "/O2", "/W4", "/WX", "/EHsc", "/DUNICODE", "/D_UNICODE", "/guard:cf")
$linkHardening = @("/MACHINE:X64", "/GUARD:CF", "/DYNAMICBASE", "/NXCOMPAT", "/HIGHENTROPYVA")

# 1. WatchKeyMockAuthService.exe
$svcExe = Join-Path $outDir "WatchKeyMockAuthService.exe"
& cl.exe @commonFlags "/Fo$outDir\" "/Fe$svcExe" (Join-Path $stage2Dir "WatchKeyMockAuthService.cpp") /link @linkHardening advapi32.lib wtsapi32.lib
if ($LASTEXITCODE -ne 0) { throw "WatchKeyMockAuthService build failed" }

# 2. WatchKeyGrantTool.exe
$toolExe = Join-Path $outDir "WatchKeyGrantTool.exe"
& cl.exe @commonFlags "/Fo$outDir\" "/Fe$toolExe" (Join-Path $stage2Dir "WatchKeyGrantTool.cpp") /link @linkHardening advapi32.lib wtsapi32.lib
if ($LASTEXITCODE -ne 0) { throw "WatchKeyGrantTool build failed" }

# 3. WatchKeyStage2Provider.dll
$dllFile = Join-Path $outDir "WatchKeyStage2Provider.dll"
$defFile = Join-Path $stage2Dir "WatchKeyStage2Provider.def"
& cl.exe @commonFlags "/LD" "/Fo$outDir\" "/Fe$dllFile" (Join-Path $stage2Dir "WatchKeyStage2Provider.cpp") /link "/DEF:$defFile" @linkHardening ole32.lib uuid.lib advapi32.lib shlwapi.lib secur32.lib bcrypt.lib gdi32.lib
if ($LASTEXITCODE -ne 0) { throw "WatchKeyStage2Provider build failed" }

foreach ($f in @($svcExe, $toolExe, $dllFile)) {
    Write-Output ("Built: " + $f)
    Write-Output ("SHA256: " + (Get-FileHash -Algorithm SHA256 -LiteralPath $f).Hash)
}
