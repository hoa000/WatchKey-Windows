$ErrorActionPreference = "Stop"

$probeDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$outDir = Join-Path $probeDir "build-x64"
New-Item -ItemType Directory -Path $outDir -Force | Out-Null

$vcvars = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if (-not (Test-Path -LiteralPath $vcvars)) {
    throw "vcvars64.bat not found at $vcvars"
}

$envLines = cmd.exe /c "`"$vcvars`" >nul && set"
foreach ($line in $envLines) {
    $eq = $line.IndexOf('=')
    if ($eq -gt 0) {
        [System.Environment]::SetEnvironmentVariable($line.Substring(0, $eq), $line.Substring($eq + 1), "Process")
    }
}

$src = Join-Path $probeDir "WatchKeySession0BtProbe.cpp"
$exe = Join-Path $outDir "WatchKeySession0BtProbe.exe"

& cl.exe /nologo /utf-8 /std:c++20 /O2 /W4 /WX /EHsc /DUNICODE /D_UNICODE /guard:cf `
    "/Fo$outDir\" "/Fe$exe" $src `
    /link /MACHINE:X64 /GUARD:CF /DYNAMICBASE /NXCOMPAT /HIGHENTROPYVA `
    windowsapp.lib ws2_32.lib crypt32.lib advapi32.lib

if ($LASTEXITCODE -ne 0) {
    throw "Build failed with exit code $LASTEXITCODE"
}

Write-Output "Built: $exe"
Write-Output ("SHA256: " + (Get-FileHash -Algorithm SHA256 -LiteralPath $exe).Hash)
