# Checks the texts, runs the self-test, builds the plugin and packs ExpeditionPlanner.zip as
# POE2Fixer's Plugin Manager expects it: Plugins/ExpeditionPlanner/ExpeditionPlanner.dll + lang/.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
Set-Location $root
function Test-Exit($what) { if ($LASTEXITCODE -ne 0) { throw "$what failed ($LASTEXITCODE)" } }

& "$PSScriptRoot\get_sdk.ps1"
node tools\gen_lang.js Plugins\ExpeditionPlanner; Test-Exit 'gen_lang'
node tools\check_lang.js Plugins\ExpeditionPlanner; Test-Exit 'check_lang'

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Visual Studio 2022 (or its Build Tools) with C++ is needed' }

$out = Join-Path $root 'x64\tests'
New-Item -ItemType Directory -Force $out | Out-Null
$bat = Join-Path $out 'build.bat'
@"
@echo off
call "$vs\VC\Auxiliary\Build\vcvars64.bat" >nul
cl /nologo /std:c++20 /EHsc /W4 /permissive- /utf-8 /O2 /I Plugins\ExpeditionPlanner\src /I tests tests\ExpeditionProbeTests.cpp /Fox64\tests\ /Fe:x64\tests\ExpeditionProbeTests.exe || exit /b 1
cl /nologo /std:c++20 /EHsc /W4 /permissive- /utf-8 /O2 /I Plugins\ExpeditionPlanner\src /I tests tests\ExpeditionRuneTests.cpp /Fox64\tests\ /Fe:x64\tests\ExpeditionRuneTests.exe || exit /b 1
cl /nologo /std:c++20 /EHsc /W4 /permissive- /utf-8 /O2 /I Plugins\ExpeditionPlanner\src /I tests tests\ExpeditionRouteTests.cpp /Fox64\tests\ /Fe:x64\tests\ExpeditionRouteTests.exe || exit /b 1
cl /nologo /std:c++20 /EHsc /W4 /permissive- /utf-8 /O2 /I Plugins\ExpeditionPlanner\src /I tests /D_CRT_SECURE_NO_WARNINGS tests\ExpeditionPanelTests.cpp /Fox64\tests\ /Fe:x64\tests\ExpeditionPanelTests.exe || exit /b 1
"@ | Set-Content -Encoding ascii $bat
cmd /c $bat; Test-Exit 'test build'
& "$out\ExpeditionProbeTests.exe" $out; Test-Exit 'log test'
& "$out\ExpeditionRuneTests.exe"; Test-Exit 'rune test'
& "$out\ExpeditionPanelTests.exe"; Test-Exit 'window test'
# With POE2Fixer's recipe table (and a recorded walkable grid) as arguments it tests more; neither is in this repository.
& "$out\ExpeditionRouteTests.exe"; Test-Exit 'route test'

& "$vs\MSBuild\Current\Bin\MSBuild.exe" ExpeditionPlanner.sln /p:Configuration=Release /p:Platform=x64 /m /nologo /v:minimal
Test-Exit 'plugin build'

# Written entry by entry: Compress-Archive of Windows PowerShell stores backslashes.
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
$zip = Join-Path $root 'x64\ExpeditionPlanner.zip'
if (Test-Path $zip) { Remove-Item $zip }
$archive = [IO.Compression.ZipFile]::Open($zip, 'Create')
try {
    $built = Join-Path $root 'x64\Release\Plugins\ExpeditionPlanner'
    foreach ($f in 'ExpeditionPlanner.dll', 'lang/en.json', 'lang/ru.json') {
        [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, (Join-Path $built $f), "Plugins/ExpeditionPlanner/$f")
    }
} finally { $archive.Dispose() }
Write-Host "Packed $zip"
