<#
  Builds release zips of DarnToc for Windows: one per architecture, ready for a GitHub release.

    .\build-release.ps1                 # ARM64 and x64
    .\build-release.ps1 -Arch x64       # just one

  Needs: Visual Studio (C++ desktop workload, ARM64 and x64 build tools), Qt 6 for MSVC (ARM64 and/or
  64-bit kits, from the Qt Maintenance Tool), and the Blackmagic RAW SDK in ..\BRAW-SDK
  (Win\Include, Win\Libraries and Documents, as unzipped from Blackmagic's download), and FFmpeg
  from FFmpeg-8.1-for-DarnToc.zip unzipped into the Developer folder.
  Output: dist\DarnToc-<version>-windows-<arch>.zip
#>
param(
    [ValidateSet('arm64', 'x64')]
    [string[]]$Arch = @('arm64', 'x64'),
    [string]$QtRoot = 'C:\Qt'
)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$sdk = (Resolve-Path (Join-Path $root '..\BRAW-SDK')).Path
$ffmpegRoot = @((Join-Path $root '..\FFmpeg'), (Join-Path $root '..\FFmpeg-8.1-for-DarnToc\FFmpeg')) |
              Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $ffmpegRoot) { throw 'FFmpeg not found. Unzip FFmpeg-8.1-for-DarnToc.zip into the Developer folder.' }
$version = ([regex]::Match((Get-Content (Join-Path $root 'CMakeLists.txt') -Raw), 'project\(DarnToc VERSION ([\d.]+)')).Groups[1].Value -replace '^(\d+\.\d+)\.0$', '$1'   # 1.7.0 is shown as 1.7
$cmake = Join-Path $QtRoot 'Tools\CMake\bin\cmake.exe'
$ninja = Join-Path $QtRoot 'Tools\Ninja\ninja.exe'
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { $vs = & $vswhere -latest -products * -property installationPath }
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvarsall.bat'
$hostIsArm = $env:PROCESSOR_ARCHITECTURE -eq 'ARM64'
$qtVersion = (Get-ChildItem $QtRoot -Directory | Where-Object Name -match '^6\.\d+\.\d+$' |
              Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1).Name

Write-Host "DarnToc $version · Qt $qtVersion · Visual Studio at $vs" -ForegroundColor Cyan

foreach ($a in $Arch) {
    $qt = Join-Path $QtRoot "$qtVersion\$(if ($a -eq 'arm64') { 'msvc2022_arm64' } else { 'msvc2022_64' })"
    if (-not (Test-Path $qt)) { throw "Qt for $a not found at $qt. Add it with the Qt Maintenance Tool." }
    $vcArg = if ($hostIsArm) { if ($a -eq 'arm64') { 'arm64' } else { 'arm64_amd64' } }
             else            { if ($a -eq 'arm64') { 'amd64_arm64' } else { 'amd64' } }
    $build = Join-Path $root "build-release\$a"
    $name = "DarnToc-$version-windows-$a"
    $stage = Join-Path $root "dist\$name"

    Write-Host "`n▸ Building $a" -ForegroundColor Cyan
    $script = Join-Path $env:TEMP "darntoc-build-$a.cmd"
    @"
@echo off
call "$vcvars" $vcArg || exit /b 1
"$cmake" -S "$root" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$qt" -DCMAKE_MAKE_PROGRAM="$ninja" || exit /b 1
"$cmake" --build "$build" || exit /b 1
"@ | Set-Content -Encoding ASCII $script
    cmd /c $script
    if ($LASTEXITCODE -ne 0) { throw "Build failed for $a" }

    Write-Host "▸ Collecting files for $a" -ForegroundColor Cyan
    if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
    New-Item -ItemType Directory $stage | Out-Null
    Copy-Item (Join-Path $build 'DarnToc.exe') $stage
    # Blackmagic RAW runtime (the build copies the right architecture's DLLs next to the exe).
    $brawLib = if ($a -eq 'arm64') { Join-Path $sdk 'Win\Libraries\ARM64' } else { Join-Path $sdk 'Win\Libraries' }
    Get-ChildItem $brawLib -Filter *.dll | Copy-Item -Destination $stage

    # Qt libraries and plugins. Translations are kept: Qt's own Spanish and Japanese button texts.
    & (Join-Path $qt 'bin\windeployqt.exe') --release --no-compiler-runtime --no-system-d3d-compiler --no-opengl-sw `
        --skip-plugin-types qmltooling,generic,networkinformation,tls --dir $stage (Join-Path $stage 'DarnToc.exe')
    if ($LASTEXITCODE -ne 0) { throw "windeployqt failed for $a" }

    # DarnToc only plays sound. Use Windows' own media backend and drop FFmpeg (about 100 MB) if both came along.
    $mm = Join-Path $stage 'multimedia'
    if ((Test-Path (Join-Path $mm 'windowsmediaplugin.dll')) -and (Test-Path (Join-Path $mm 'ffmpegmediaplugin.dll'))) {
        Remove-Item (Join-Path $mm 'ffmpegmediaplugin.dll')
        Get-ChildItem $stage -Filter '*.dll' | Where-Object Name -match '^(avcodec|avformat|avutil|swresample|swscale)-\d+\.dll$' | Remove-Item
    }

    # FFmpeg (LGPL) for ProRes: after the pruning above, which removes Qt's own copy.
    $ffmpeg = Join-Path $ffmpegRoot $a
    Get-ChildItem (Join-Path $ffmpeg 'bin') -Filter *.dll | Copy-Item -Destination $stage

    # Visual C++ runtime, app-local, so nothing needs installing.
    $redist = Get-ChildItem (Join-Path $vs 'VC\Redist\MSVC') -Directory | Where-Object Name -match '^\d' |
              Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1
    $crt = Get-ChildItem (Join-Path $redist.FullName $a) -Directory -Filter 'Microsoft.VC*.CRT' | Select-Object -First 1
    Get-ChildItem $crt.FullName -Filter *.dll | Copy-Item -Destination $stage

    # Licences and notes.
    $licences = New-Item -ItemType Directory (Join-Path $stage 'Licences')
    foreach ($pair in @(@('License.rtf', 'Blackmagic RAW SDK Licence.rtf'),
                        @('Third Party Licenses.rtf', 'Blackmagic RAW SDK Third Party Licences.rtf'))) {
        $src = Join-Path $sdk "Documents\$($pair[0])"
        if (Test-Path $src) { Copy-Item $src (Join-Path $licences $pair[1]) }
        else { Write-Warning "Missing $src. Copy the SDK's Documents folder into $sdk before publishing." }
    }
    Copy-Item (Join-Path $ffmpeg 'LICENSE.txt') (Join-Path $licences 'FFmpeg LGPL Licence.txt')
    Copy-Item (Join-Path $ffmpegRoot 'README.txt') (Join-Path $licences 'FFmpeg - where the source is.txt')
    Copy-Item (Join-Path $root 'README-Windows.txt') (Join-Path $stage 'README.txt')

    $zip = Join-Path $root "dist\$name.zip"
    if (Test-Path $zip) { Remove-Item $zip }
    Compress-Archive -Path $stage -DestinationPath $zip
    $mb = [math]::Round((Get-Item $zip).Length / 1MB, 1)
    Write-Host "✓ $zip ($mb MB)" -ForegroundColor Green
}
