<#
.SYNOPSIS
    Builds a distributable zip of the OpenShim install for a fresh Battlezone 98
    Redux install.

.DESCRIPTION
    The install is a SET, not a single file: winmm.dll (bootstrap), bzloader.dll
    (plugin host), plugins/openshim.dll (runtime), openshim/patches.json and
    openshim/early_addresses.ini (address + guard-byte table), the Enhanced
    renderer resources and the UI tiles. Mixing versions makes the runtime
    resolve patch names to address 0 and silently skip them, so they always
    ship together - the same set scripts\Deploy-OpenShim.ps1 places in a game
    directory.

    Requires a built tree (build BZROpenShim.sln Release|Win32 first). Refuses
    to package stale outputs (a DLL older than the sources its project
    compiles).

.PARAMETER Configuration
    Build configuration to package. Defaults to Release.

.PARAMETER OutDir
    Where the staging folder and zip are written. Defaults to <repo>\dist.

.PARAMETER IniPath
    openshim.ini to seed the package with. Defaults to the deployed game ini
    (keeps the current tuning, e.g. StartScrap), else the repo copy.

.PARAMETER GameDir
    Game install the deployed ini is read from. Defaults to the local test
    install.

.EXAMPLE
    .\Package-OpenShim.ps1
#>
[CmdletBinding()]
param(
    [ValidateSet('Release', 'Debug')]
    [string]$Configuration = 'Release',
    [string]$OutDir,
    [string]$IniPath,
    [string]$GameDir = "D:\SteamLibrary\steamapps\common\Battlezone 98 Redux"
)

$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent $PSScriptRoot
if (-not $OutDir) { $OutDir = Join-Path $repoRoot 'dist' }
$stamp = Get-Date -Format 'yyyyMMdd'

# Source -> path inside the game folder. Same set as Deploy-OpenShim.ps1.
$files = @(
    @{ Src = Join-Path $repoRoot "bin\$Configuration\winmm.dll";            Rel = 'winmm.dll';            Project = 'BZROpenShim.vcxproj' },
    @{ Src = Join-Path $repoRoot "bin\$Configuration\bzloader.dll";         Rel = 'bzloader.dll';         Project = 'BZLoader.vcxproj' },
    @{ Src = Join-Path $repoRoot "bin\$Configuration\plugins\openshim.dll"; Rel = 'plugins\openshim.dll'; Project = 'Plugin_OpenShim.vcxproj' },
    @{ Src = Join-Path $repoRoot 'scripts\patches.json';                     Rel = 'openshim\patches.json' },
    @{ Src = Join-Path $repoRoot 'scripts\early_addresses.ini';              Rel = 'openshim\early_addresses.ini' },
    @{ Src = Join-Path $repoRoot 'resources\openshim\OpenShimAssets.ini';    Rel = 'openshim\OpenShimAssets.ini' }
)

$renderSourceDir = Join-Path $repoRoot 'resources\renderer\enhanced'
$uiSourceDir = Join-Path $repoRoot 'resources\ui\custom_widgets'
$uiFiles = @(
    'osh_preview_white.png',
    'osh_reticle_center.png', 'osh_menu_theme_center.png',
    'uiline.png', 'uiplate.png', 'uibtn.png', 'uibtnhv.png',
    'osh_career_center.png',
    'osh_prelobby_center.png',
    'osh_lan_center.png',
    'osh_bans_center.png',
    'osh_database_center.png',
    'osh_options_center.png',
    'osh_hub_center.png',
    'osh_category_center.png',
    'osh_tile_hv.png', 'osh_tile_ck.png',
    'osh_value_hv.png', 'osh_value_ck.png',
    'osh_keys_center.png', 'osh_key_hv.png', 'osh_key_ck.png',
    'osh_tool_hv.png', 'osh_tool_ck.png',
    'osh_bd_win.png', 'osh_bd_fail.png', 'osh_ch_fail.png',
    'odyssey.ogv'
)

foreach ($f in $files) {
    if (-not (Test-Path -LiteralPath $f.Src)) {
        throw "Missing build output: $($f.Src). Build $Configuration|Win32 first."
    }
}

# Refuse stale outputs, exactly like the deploy script: a DLL older than any
# source its own project compiles means the package would carry old code.
$stale = foreach ($f in $files | Where-Object { $_.Project }) {
    [xml]$project = Get-Content -LiteralPath (Join-Path $repoRoot $f.Project)
    $built = (Get-Item -LiteralPath $f.Src).LastWriteTimeUtc
    $newer = $project.Project.ItemGroup |
        ForEach-Object { $_.ClCompile; $_.ResourceCompile } |
        Where-Object { $_ } |
        ForEach-Object { Join-Path $repoRoot $_.Include } |
        Where-Object { (Test-Path -LiteralPath $_) -and (Get-Item -LiteralPath $_).LastWriteTimeUtc -gt $built } |
        Select-Object -First 1
    if ($newer) { "$($f.Src) is older than $newer" }
}
if ($stale) {
    throw "Stale build output; build BZROpenShim.sln ($Configuration|Win32) first:`n$($stale -join "`n")"
}

$dll = Get-Item -LiteralPath (Join-Path $repoRoot "bin\$Configuration\plugins\openshim.dll")
$version = $dll.VersionInfo.FileVersion
if (-not $version) { $version = '0.0.0.0' }

$stageName = "OpenShim-$version-$stamp"
$stage = Join-Path $OutDir $stageName
if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
New-Item -ItemType Directory -Force -Path $stage | Out-Null

foreach ($f in $files) {
    $target = Join-Path $stage $f.Rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $target) | Out-Null
    Copy-Item -LiteralPath $f.Src -Destination $target -Force
}

# Enhanced renderer resources: the DLL validates resources.version at startup,
# so all of them travel with it.
$renderTarget = Join-Path $stage 'openshim\renderer\enhanced'
New-Item -ItemType Directory -Force -Path $renderTarget | Out-Null
Copy-Item -Path (Join-Path $renderSourceDir '*') -Destination $renderTarget -Force
$resourcesVersion = (Get-Content -Raw -LiteralPath (Join-Path $renderTarget 'resources.version')).Trim()

# DXVK pair, shipped PARKED beside the exe: the [Graphics] Renderer = Vulkan
# choice renames these active at boot, so a plain install keeps running stock
# Direct3D until the row is picked. The zlib license travels with them.
foreach ($name in @('d3d11.dll.dxvk-off', 'dxgi.dll.dxvk-off')) {
    $dxvkSource = Join-Path $repoRoot ('resources\dxvk\' + $name)
    if (-not (Test-Path -LiteralPath $dxvkSource)) {
        throw "Missing DXVK resource: $dxvkSource"
    }
    Copy-Item -LiteralPath $dxvkSource -Destination (Join-Path $stage $name) -Force
}
Copy-Item -LiteralPath (Join-Path $repoRoot 'resources\dxvk\DXVK-LICENSE.txt') `
    -Destination (Join-Path $stage 'openshim\DXVK-LICENSE.txt') -Force

# UI tiles the native Settings/Keybind pages assemble at runtime.
$uiTarget = Join-Path $stage 'openshim\ui'
New-Item -ItemType Directory -Force -Path $uiTarget | Out-Null
foreach ($name in $uiFiles) {
    $source = Join-Path $uiSourceDir $name
    if (-not (Test-Path -LiteralPath $source)) {
        throw "Missing OpenShim UI resource: $source"
    }
    Copy-Item -LiteralPath $source -Destination (Join-Path $uiTarget $name) -Force
}

# Settings: seed the package with the tuned ini (the flags this rig runs with),
# and keep the pristine example beside it for reference.
if (-not $IniPath) {
    $deployedIni = Join-Path $GameDir 'openshim\openshim.ini'
    $IniPath = if (Test-Path -LiteralPath $deployedIni) { $deployedIni } else { Join-Path $repoRoot 'openshim.ini' }
}
if (-not (Test-Path -LiteralPath $IniPath)) {
    throw "No ini to seed the package with: $IniPath"
}
Copy-Item -LiteralPath $IniPath -Destination (Join-Path $stage 'openshim\openshim.ini') -Force
$exampleIni = Join-Path $repoRoot 'openshim.ini.example'
if (Test-Path -LiteralPath $exampleIni) {
    Copy-Item -LiteralPath $exampleIni -Destination (Join-Path $stage 'openshim\openshim.ini.example') -Force
}

# Verify the staged tree before zipping.
foreach ($f in $files) {
    $target = Join-Path $stage $f.Rel
    if (-not (Test-Path -LiteralPath $target -PathType Leaf)) {
        throw "Package is incomplete: $($f.Rel) missing from the stage"
    }
    if ((Get-FileHash -Algorithm SHA256 -LiteralPath $f.Src).Hash -ne
        (Get-FileHash -Algorithm SHA256 -LiteralPath $target).Hash) {
        throw "Package copy differs from the build output: $($f.Rel)"
    }
}
$renderCount = @(Get-ChildItem -LiteralPath $renderTarget).Count
if ($renderCount -lt 100) { throw "Renderer resources look short: $renderCount files" }
$uiCount = @(Get-ChildItem -LiteralPath $uiTarget).Count
if ($uiCount -ne $uiFiles.Count) { throw "UI resources look short: $uiCount of $($uiFiles.Count) files" }

$installText = @"
OpenShim $version - Battlezone 98 Redux runtime patch

REQUIRES
  Battlezone 98 Redux 2.2.301 (the build every entry in openshim\patches.json
  was verified against). The runtime checks each patch's guard bytes at
  startup: on a different build patches that do not match are skipped (the log
  says so) - nothing crashes, but the features below may not all arm.

INSTALL
  1. Close Battlezone 98 Redux.
  2. Copy the CONTENTS of this folder into the game folder (where
     battlezone98redux.exe lives), merging and overwriting:
         winmm.dll
         bzloader.dll
         plugins\openshim.dll
         openshim\patches.json
         openshim\early_addresses.ini
         openshim\OpenShimAssets.ini
         openshim\openshim.ini          (only if you have no tuned copy)
         openshim\renderer\enhanced\*
         openshim\ui\*
         d3d11.dll.dxvk-off / dxgi.dll.dxvk-off   Vulkan (DXVK) pair, parked;
                                enable via Options > OpenShim Features >
                                Graphics > Renderer = Vulkan (restart)
  3. Launch the game normally. The shim loads through winmm.dll ->
     bzloader.dll -> plugins\openshim.dll.

VERIFY
  logs\openshim.log should show:
      [OVERFLOW] Baseline ExtendedUnitCap=yes GroupMemberMenu=yes
      ExtendedBuildingCap=yes (SP-only)
      [OVERFLOW] install complete ... build gate yes, free slot yes, ...
  logs\openshim_crash.log should be empty (0 bytes).

WHAT THIS BUILD ADDS (single player unless noted)
  ExtendedUnitCap        build more than 10 units per category; the extras sit
                         on a second command-panel page - press Alt
                         ("Change Page" row); a "PAGE 2/2" chip shows while it
                         is up; Ctrl+2 selects page-2 units too
  ExtendedBuildingCap    build more than 10 of any structure type (power,
                         comm, repair, supply, silo, barracks, gun tower);
                         extra barracks still feed pilots
  Plus the OpenShim feature set it was built on (RTS order queue, rally
  points, group tools, renderer fixes...). Flags live in
  openshim\openshim.ini and in the game's Options menu.

UNINSTALL
  Delete winmm.dll, bzloader.dll, plugins\openshim.dll and the openshim
  folder. The game then runs fully stock.

NOTES
  - Ship these files together, never a lone DLL: patches.json and
    early_addresses.ini carry the addresses the DLL asks for by name.
  - openshim.ini is your settings file; an upgrade should keep it.
  - Multiplayer with other OpenShim users is a separate, later step.
"@
Set-Content -LiteralPath (Join-Path $stage 'INSTALL.txt') -Value $installText -Encoding ASCII

$zipPath = Join-Path $OutDir "$stageName.zip"
if (Test-Path -LiteralPath $zipPath) { Remove-Item -LiteralPath $zipPath -Force }
Compress-Archive -Path (Join-Path $stage '*') -DestinationPath $zipPath -CompressionLevel Optimal

$zip = Get-Item -LiteralPath $zipPath
$hash = (Get-FileHash -Algorithm SHA256 -LiteralPath $zipPath).Hash
Write-Host ("packaged {0}" -f $zipPath)
Write-Host ("  version          {0}" -f $version)
Write-Host ("  renderer files   {0} (resources.version {1})" -f $renderCount, $resourcesVersion)
Write-Host ("  ui files         {0}" -f $uiCount)
Write-Host ("  zip size         {0:N0} bytes" -f $zip.Length)
Write-Host ("  sha256           {0}" -f $hash)
Write-Host ("  staging folder   {0}" -f $stage)
