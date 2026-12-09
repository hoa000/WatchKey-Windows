$ErrorActionPreference = "Stop"

$projectRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$windowsRoot = Split-Path -Parent $projectRoot
$cacheRoot = Join-Path $windowsRoot ".cache"
$sourcePath = Join-Path $projectRoot "Program.cs"
$outputPath = Join-Path $projectRoot "WatchKey.BleBridge.exe"
$assetsPath = Join-Path $projectRoot "Assets"
$frameworkPath = "C:\Windows\Microsoft.NET\Framework64\v4.0.30319"
$cscPath = Join-Path $frameworkPath "csc.exe"
$runtimePath = Join-Path $frameworkPath "System.Runtime.WindowsRuntime.dll"
$contractPath = Join-Path $cacheRoot "sdk-contracts\ref\netstandard2.0"

if (-not (Test-Path -LiteralPath $contractPath)) {
    & (Join-Path $projectRoot "BootstrapTools.ps1")
}

New-Item -ItemType Directory -Path $assetsPath -Force | Out-Null

Add-Type -AssemblyName System.Drawing

function New-BridgeIcon {
    param(
        [int]$Width,
        [int]$Height,
        [string]$Path
    )

    $bitmap = New-Object System.Drawing.Bitmap $Width, $Height
    $graphics = [System.Drawing.Graphics]::FromImage($bitmap)

    try {
        $graphics.Clear([System.Drawing.Color]::FromArgb(18, 18, 18))
        $brush = New-Object System.Drawing.SolidBrush(
            [System.Drawing.Color]::White
        )

        try {
            $fontSize = [Math]::Max(10, [Math]::Floor($Height / 3))
            $font = New-Object System.Drawing.Font(
                "Segoe UI",
                $fontSize,
                [System.Drawing.FontStyle]::Bold
            )

            try {
                $format = New-Object System.Drawing.StringFormat
                $format.Alignment =
                    [System.Drawing.StringAlignment]::Center
                $format.LineAlignment =
                    [System.Drawing.StringAlignment]::Center

                $graphics.DrawString(
                    "WK",
                    $font,
                    $brush,
                    (New-Object System.Drawing.RectangleF 0, 0, $Width, $Height),
                    $format
                )
            }
            finally {
                $font.Dispose()
            }
        }
        finally {
            $brush.Dispose()
        }

        $bitmap.Save(
            $Path,
            [System.Drawing.Imaging.ImageFormat]::Png
        )
    }
    finally {
        $graphics.Dispose()
        $bitmap.Dispose()
    }
}

New-BridgeIcon 44 44 (Join-Path $assetsPath "Square44x44Logo.png")
New-BridgeIcon 150 150 (Join-Path $assetsPath "Square150x150Logo.png")
New-BridgeIcon 50 50 (Join-Path $assetsPath "StoreLogo.png")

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
    "/target:winexe",
    "/platform:x64",
    "/langversion:5",
    "/out:$outputPath"
) + $references + @($sourcePath)

& $cscPath $arguments

if ($LASTEXITCODE -ne 0) {
    throw "C# build failed with exit code $LASTEXITCODE"
}

Write-Output "Built: $outputPath"
