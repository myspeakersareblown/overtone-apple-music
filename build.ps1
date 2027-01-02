# Overtone builder: compiles overtone.exe and overtone_core.dll with MSVC. No CMake, no NuGet.
#   .\build.ps1            Release build into build\Release
#   .\build.ps1 -Debug     Debug build into build\Debug
#   .\build.ps1 -Clean     wipe build\ first
#   .\build.ps1 -Run       build, then attach to Apple Music
#   .\build.ps1 -Package   build, then zip a release into dist\
#   .\build.ps1 -Arch arm64   the same for Windows on ARM (into build\Release-arm64)
#
# The WinUI 3 C++/WinRT projection is generated from the installed Apple Music's own metadata
# (its Microsoft.*.winmd files), so the core always matches the WinUI version the app ships.
param([switch]$Debug, [switch]$Clean, [switch]$Run, [switch]$Package, [string]$Version = '0.1.0',
      [ValidateSet('x64', 'arm64')][string]$Arch = 'x64')
$ErrorActionPreference = 'Stop'
$sw = [Diagnostics.Stopwatch]::StartNew()
$root = $PSScriptRoot
$config = if ($Debug) { 'Debug' } else { 'Release' }
$suffix = if ($Arch -eq 'x64') { '' } else { "-$Arch" }
$out = Join-Path $root "build\$config$suffix"
$obj = Join-Path $out 'obj'
if ($Clean -and (Test-Path "$root\build")) { Remove-Item "$root\build" -Recurse -Force }
New-Item -ItemType Directory -Force "$obj\core", "$obj\cli", "$out\themes" | Out-Null

# --- MSVC environment (cached, so repeat builds skip vcvars) ---
$envCache = Join-Path $root "build\.vcenv$suffix"
if (-not (Test-Path $envCache)) {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    $component, $vcvars = if ($Arch -eq 'x64') { 'x86.x64', 'vcvars64.bat' } else { 'ARM64', 'vcvarsamd64_arm64.bat' }
    $vs = & $vswhere -latest -products * -requires "Microsoft.VisualStudio.Component.VC.Tools.$component" -property installationPath
    if (-not $vs) { throw "Visual Studio with the C++ $Arch tools was not found." }
    $env:PATH = "$(Split-Path $vswhere);$env:PATH"   # vcvars calls vswhere by name
    $vars = cmd /c "`"$vs\VC\Auxiliary\Build\$vcvars`" >nul 2>&1 && set"
    if (-not ($vars -match '^INCLUDE=')) { throw "$vcvars did not produce an MSVC environment." }
    $vars | Set-Content $envCache -Encoding utf8
}
Get-Content $envCache | ForEach-Object { if ($_ -match '^([^=]+)=(.*)$') { Set-Item "env:$($Matches[1])" $Matches[2] } }
$sdkVer = $env:WindowsSDKVersion.TrimEnd('\')
$sdkInc = Join-Path $env:WindowsSdkDir "Include\$sdkVer"

# --- WinUI projection from Apple Music's metadata (regenerated only when Apple Music updates) ---
$pkg = Get-AppxPackage -Name 'AppleInc.AppleMusicWin'
if (-not $pkg) { throw 'Apple Music (Microsoft Store) is not installed.' }
# Kept in a short folder: projection file paths are long and would pass Windows' 260-character limit.
# Keyed on the SDK too: the generated headers must match the SDK's own C++/WinRT base.h.
$cache = Join-Path $env:LOCALAPPDATA "OvertoneBuild\$($pkg.Version)-$sdkVer"
$gen = Join-Path $cache 'winrt'
$stamp = Join-Path $gen '.source'
if (-not (Test-Path "$gen\winrt\AMP.Services.h")) {
    Write-Host "Generating WinUI projection from $($pkg.PackageFullName)..."
    Remove-Item $cache -Recurse -Force -ErrorAction SilentlyContinue
    New-Item -ItemType Directory -Force "$cache\winmd", $gen | Out-Null
    # WinUI / Windows App SDK metadata, plus Apple's AMP.* metadata for its player.
    # Generated locally from the installed app; never committed or shipped.
    Get-ChildItem $pkg.InstallLocation -Filter '*.winmd' | Where-Object Name -match '^(Microsoft|AMP)\.' | Copy-Item -Destination "$cache\winmd"
    $cppwinrt = Join-Path $env:WindowsSdkDir "bin\$sdkVer\x64\cppwinrt.exe"
    & $cppwinrt -input "$cache\winmd" -reference sdk -output $gen
    if ($LASTEXITCODE -ne 0) { throw 'cppwinrt failed.' }
    $pkg.PackageFullName | Set-Content $stamp
}

$common = @('/nologo', '/std:c++20', '/EHsc', '/W4', '/permissive-', '/utf-8', '/Zi', '/bigobj',
            '/DUNICODE', '/D_UNICODE', '/DWIN32_LEAN_AND_MEAN', '/DNOMINMAX')
$common += if ($Debug) { '/Od', '/MTd', '/D_DEBUG' } else { '/O2', '/MT', '/DNDEBUG', '/DWINRT_NO_SOURCE_LOCATION' }  # no build paths in release binaries
$winrtInc = @('/external:W0', "/external:I$gen", "/external:I$sdkInc\cppwinrt")
# The Apple Music build the projection came from; the core keeps version-specific tricks to that build.
$buildInfo = Join-Path $gen 'overtone_build.h'
$buildLine = "#define OT_APPLE_MUSIC_PACKAGE L`"$($pkg.PackageFullName)`""
if (-not (Test-Path $buildInfo) -or (Get-Content $buildInfo -Raw).Trim() -ne $buildLine) { Set-Content $buildInfo $buildLine -Encoding ascii }
$libs = 'ole32.lib', 'oleaut32.lib', 'user32.lib', 'shell32.lib', 'advapi32.lib', 'gdi32.lib', 'comctl32.lib', 'dwmapi.lib', 'CoreMessaging.lib', 'winhttp.lib', 'mmdevapi.lib', 'windowsapp.lib'

function Invoke-Tool([string]$what, [string]$exe, [string[]]$toolArgs) {
    # Print compiler output straight away, minus cl's echo of each file name.
    & $exe @toolArgs | Where-Object { $_ -notmatch '^\s*\w+\.cpp\s*$' -and $_ -notmatch 'Creating library' } | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "$what failed." }
}

# 1. precompiled header for the WinUI layer (rebuilt only when it or the projection changes)
$pch = "$obj\core\pch.pch"
$pchStale = -not (Test-Path $pch) -or
    (Get-Item "$root\src\core\pch.h").LastWriteTime -gt (Get-Item $pch).LastWriteTime -or
    (Get-Item $stamp).LastWriteTime -gt (Get-Item $pch).LastWriteTime
if ($pchStale) {
    Write-Host 'Building precompiled WinUI header...'
    Invoke-Tool 'pch' cl.exe ($common + $winrtInc + @('/c', '/Ycpch.h', "/Fp$pch", "/Fo$obj\core\pch.obj",
        "/Fd$obj\core\core.pdb", "$root\src\core\pch.cpp"))
}
# 2. WinUI layer, 3. engine, then link
Invoke-Tool 'ui.cpp, player.cpp, extras.cpp, discord.cpp, song.cpp, vizview.cpp' cl.exe ($common + $winrtInc + @('/c', '/MP', '/Yupch.h', "/Fp$pch", "/Fo$obj\core\",
    "/Fd$obj\core\core.pdb", "$root\src\core\ui.cpp", "$root\src\core\player.cpp", "$root\src\core\extras.cpp", "$root\src\core\discord.cpp", "$root\src\core\song.cpp", "$root\src\core\vizview.cpp"))
Invoke-Tool 'engine' cl.exe ($common + @('/c', '/MP', "/Fo$obj\core\", "/Fd$obj\core\core.pdb",
    "$root\src\core\tap.cpp", "$root\src\core\theme.cpp", "$root\src\core\viz.cpp"))
Invoke-Tool 'overtone_core.dll' link.exe (@('/nologo', '/DLL', "/DEF:$root\src\core\core.def", '/DEBUG', '/PDBALTPATH:%_PDB%', '/OPT:REF', '/OPT:ICF',
    "/OUT:$out\overtone_core.dll", "/PDB:$out\overtone_core.pdb", "$obj\core\pch.obj", "$obj\core\ui.obj",
    "$obj\core\player.obj", "$obj\core\extras.obj", "$obj\core\discord.obj", "$obj\core\tap.obj", "$obj\core\theme.obj", "$obj\core\viz.obj", "$obj\core\song.obj", "$obj\core\vizview.obj") + $libs)

Invoke-Tool 'overtone.exe' cl.exe ($common + @("/Fo$obj\cli\", "/Fd$obj\cli\", "$root\src\cli\main.cpp",
    "/Fe$out\overtone.exe", '/link', '/DEBUG', '/PDBALTPATH:%_PDB%', '/OPT:REF', '/OPT:ICF') + $libs)
# The same source as a windowless program: "Start with Apple Music".
New-Item -ItemType Directory -Force "$obj\helper" | Out-Null
Invoke-Tool 'overtone-helper.exe' cl.exe ($common + @('/DOT_HELPER', "/Fo$obj\helper\", "/Fd$obj\helper\", "$root\src\cli\main.cpp",
    "/Fe$out\overtone-helper.exe", '/link', '/SUBSYSTEM:WINDOWS', '/ENTRY:wmainCRTStartup', '/DEBUG', '/PDBALTPATH:%_PDB%', '/OPT:REF', '/OPT:ICF') + $libs)

Remove-Item "$out\themes\*.css" -Force -ErrorAction SilentlyContinue  # drop themes deleted from source
Copy-Item "$root\themes\*.css" "$out\themes\" -Force
Write-Host ("Built {0} in {1:N1}s -> {2}" -f $config, $sw.Elapsed.TotalSeconds, $out) -ForegroundColor Green

if ($Package) {
    # The published overtone.exe: the same attach, without the private developer commands.
    $public = Join-Path $out 'public'
    New-Item -ItemType Directory -Force "$public\obj" | Out-Null
    Invoke-Tool 'overtone.exe (public)' cl.exe ($common + @('/DOT_PUBLIC', "/Fo$public\obj\", "/Fd$public\obj\", "$root\src\cli\main.cpp",
        "/Fe$public\overtone.exe", '/link', '/DEBUG', '/PDBALTPATH:%_PDB%', '/OPT:REF', '/OPT:ICF') + $libs)
    $zip = Join-Path $root "dist\overtone-apple-music-v$Version-win-$Arch.zip"
    New-Item -ItemType Directory -Force (Split-Path $zip) | Out-Null
    Compress-Archive -Force -DestinationPath $zip -Path "$public\overtone.exe", "$out\overtone-helper.exe", "$out\overtone_core.dll", "$out\themes", "$root\README.md", "$root\LICENSE"
    Write-Host "Packaged $zip" -ForegroundColor Green
}
if ($Run) { & "$out\overtone.exe" }
