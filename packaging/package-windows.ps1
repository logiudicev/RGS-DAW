# Packages a Windows Release build as RGS-DAW-<version>-windows-x64.zip.
#
#   packaging/package-windows.ps1 <build dir> <version> <output dir>
#
# The program, its assets and plugin host, and the Visual C++ runtime DLLs it
# needs, so it runs without installing anything. Unsigned: SmartScreen warns
# on first run ("More info" > "Run anyway").
param([string]$Build, [string]$Version, [string]$Out)
$ErrorActionPreference = 'Stop'
$work = Join-Path ([System.IO.Path]::GetTempPath()) ("rgsdaw-pkg-" + [guid]::NewGuid())
$dir = Join-Path $work 'RGS-DAW'
New-Item -ItemType Directory -Force -Path $dir, $Out | Out-Null

Copy-Item (Join-Path $Build 'bin\rgs-daw.exe') $dir
# The plugin host is part of every Windows build: without it no plugin loads.
Copy-Item (Join-Path $Build 'bin\plughost.exe') $dir
Copy-Item -Recurse (Join-Path $Build 'bin\assets') (Join-Path $dir 'assets')

# App-local Visual C++ runtime (from the build machine's Visual Studio).
if ($env:VCToolsRedistDir) {
    $crt = Get-ChildItem -Path (Join-Path $env:VCToolsRedistDir 'x64') -Directory -Filter 'Microsoft.VC*.CRT' | Select-Object -First 1
    if ($crt) { Copy-Item (Join-Path $crt.FullName '*.dll') $dir }
}

$zip = Join-Path $Out ("RGS-DAW-$Version-windows-x64.zip")
if (Test-Path $zip) { Remove-Item $zip }
Compress-Archive -Path $dir -DestinationPath $zip
Remove-Item -Recurse -Force $work
Write-Output $zip
