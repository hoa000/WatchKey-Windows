<#
.SYNOPSIS
    Build WatchKeyZeroProvider.dll (x64) using MSVC x64 Build Tools.
.DESCRIPTION
    Auto-discovers vcvars64.bat via vswhere.exe if cl.exe is not already on PATH.
    Intended to be run inside the isolated Windows 11/10 VM with Visual Studio Build Tools (C++ x64) installed.
#>
$ErrorActionPreference = "Stop"

$srcDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$outDir = Join-Path $srcDir "build-x64"
New-Item -ItemType Directory -Path $outDir -Force | Out-Null

$cl = Get-Command cl.exe -ErrorAction SilentlyContinue
if (-not $cl) {
    $vswhere = "C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe"
    $vcvars = $null

    if (Test-Path -LiteralPath $vswhere) {
        $installPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($installPath) {
            $candidate = Join-Path $installPath "VC\Auxiliary\Build\vcvars64.bat"
            if (Test-Path -LiteralPath $candidate) {
                $vcvars = $candidate
            }
        }
    }

    if (-not $vcvars) {
        $found = Get-ChildItem -Path "C:\Program Files (x86)\Microsoft Visual Studio", "C:\Program Files\Microsoft Visual Studio" -Filter "vcvars64.bat" -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($found) {
            $vcvars = $found.FullName
        }
    }

    if (-not $vcvars) {
        throw "MSVC x64 Build Tools (vcvars64.bat / cl.exe) not found. Please install Visual Studio Build Tools with 'Desktop development with C++'."
    }

    Write-Output "Using MSVC environment: $vcvars"
    $envLines = cmd.exe /c "`"$vcvars`" >nul && set"
    foreach ($line in $envLines) {
        $eq = $line.IndexOf('=')
        if ($eq -gt 0) {
            $name = $line.Substring(0, $eq)
            $val = $line.Substring($eq + 1)
            [System.Environment]::SetEnvironmentVariable($name, $val, "Process")
        }
    }
}

$cppFile = Join-Path $srcDir "WatchKeyZeroProvider.cpp"
$defFile = Join-Path $srcDir "WatchKeyZeroProvider.def"
$dllFile = Join-Path $outDir "WatchKeyZeroProvider.dll"

& cl.exe /nologo /LD /O2 /W4 /WX /EHsc /DUNICODE /D_UNICODE /guard:cf `
    "/Fo$outDir\" "/Fe$dllFile" `
    $cppFile `
    /link "/DEF:$defFile" /MACHINE:X64 /GUARD:CF /DYNAMICBASE /NXCOMPAT /HIGHENTROPYVA `
    ole32.lib uuid.lib advapi32.lib

if ($LASTEXITCODE -ne 0) {
    throw "MSVC build failed with exit code $LASTEXITCODE"
}

Write-Output "Built: $dllFile"
Write-Output ("SHA256: " + (Get-FileHash -Algorithm SHA256 -LiteralPath $dllFile).Hash)
