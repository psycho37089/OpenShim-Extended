# Builds ONE clean install package for Battlezone 98 Redux:
#
#   OpenShim-<version>-install.zip
#     INSTALL.txt          numbered steps + settings of this build
#     install.bat          copies game\ over a chosen Battlezone folder
#     uninstall.bat        removes the shim again (with confirmation)
#     game\                files that go into the game folder (merge)
#     docs\                feature documents for this build
#     guides\steam\        archived mapmaking guides
#     source\              OpenShim-source.zip (git archive: rebuildable)
#     CHANGELOG.md         commit history of this build
#
# Requires a clean Release|Win32 build. Re-runs the release packager first, so
# stale binaries cannot slip in.
[CmdletBinding()]
param(
    [string]$OutDir,
    [string]$GameDir = "D:\SteamLibrary\steamapps\common\Battlezone 98 Redux"
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot
if (-not $OutDir) { $OutDir = Join-Path $repoRoot 'dist' }
if (-not (Test-Path -LiteralPath $OutDir)) { New-Item -ItemType Directory -Force -Path $OutDir | Out-Null }

# 1. Release install archive (stale-build and hash checks live in that script).
& (Join-Path $PSScriptRoot 'Package-OpenShim.ps1') -OutDir $OutDir -GameDir $GameDir | Out-Host
$releaseZip = Get-ChildItem -LiteralPath $OutDir -Filter 'OpenShim-*.zip' |
    Where-Object { $_.Name -notlike '*-install*' -and $_.Name -notlike '*-complete*' -and $_.Name -notlike '*-source*' } |
    Sort-Object LastWriteTime -Descending | Select-Object -First 1
if (-not $releaseZip) { throw 'Package-OpenShim.ps1 did not produce an install zip.' }

$versionMatch = [regex]::Match($releaseZip.Name, '^OpenShim-(?<v>[0-9.]+)-')
$version = if ($versionMatch.Success) { $versionMatch.Groups[1].Value } else { '0.0.0.0' }
$stageName = "OpenShim-$version-install"
$stage = Join-Path $OutDir $stageName
if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
New-Item -ItemType Directory -Force -Path $stage | Out-Null

# 2. game\ = the release tree, untouched (its contents go into the game folder).
Expand-Archive -LiteralPath $releaseZip.FullName -DestinationPath (Join-Path $stage 'game') -Force

# 2b. Ship the tuned settings. The release packager seeds openshim.ini from the
#     repo default (all off); this build is installed with the feature set the
#     shim was developed and tested with.
$ini = Join-Path $stage 'game\openshim\openshim.ini'
if (-not (Test-Path -LiteralPath $ini)) { throw 'openshim.ini missing from the release tree.' }
$tuned = [ordered]@{
    'StartScrap'              = '300'
    'ExtendedUnitCap'         = '1'
    'ExtendedBuildingCap'     = '1'
    'AIPlanScale'             = '5'
    'GroupMemberMenu'         = '1'
    'GroupStrip'              = '1'
    'PilotRegen'              = '1'
    'PilotRegenSeconds'       = '20'
    'ScrapRegen'              = '1'
    'ScrapRegenSeconds'       = '20'
    'ScrapRegenGeyserRadius'  = '60'
    'UnlimitedMinelayerMines' = '1'
    'PersistentMines'         = '1'
    'AiCreditResync'          = '1'
}
$iniText = Get-Content -LiteralPath $ini -Raw
foreach ($key in $tuned.Keys) {
    $pattern = '(?m)^' + [regex]::Escape($key) + '\s*=.*$'
    if ($iniText -match $pattern) {
        $iniText = [regex]::Replace($iniText, $pattern, "$key = $($tuned[$key])")
    } else {
        $iniText = $iniText.TrimEnd() + "`r`n$key = $($tuned[$key])`r`n"
    }
}
Set-Content -LiteralPath $ini -Value $iniText -Encoding ASCII

# 3. Source (git archive: no obj/bin).
$sourceDir = Join-Path $stage 'source'
New-Item -ItemType Directory -Force -Path $sourceDir | Out-Null
Push-Location $repoRoot
try {
    & git archive --format=zip -o (Join-Path $sourceDir 'OpenShim-source.zip') HEAD
    if ($LASTEXITCODE -ne 0) { throw 'git archive failed' }
} finally { Pop-Location }

# 4. Docs and guides.
$docsDir = Join-Path $stage 'docs'
New-Item -ItemType Directory -Force -Path $docsDir | Out-Null
foreach ($name in @('AI_PLAN_SCALE.md', 'TEAM_REGEN.md', 'ACTIVE_PATCHES.md',
                    'OFFENSIVE_UNIT_SLOT_CAP.md', 'PRODUCER_RALLY_POINTS.md',
                    'RTS_ORDER_QUEUE.md', 'STRESS_COVERAGE.md')) {
    $path = Join-Path $repoRoot ('Docs\' + $name)
    if (Test-Path -LiteralPath $path) { Copy-Item -LiteralPath $path -Destination $docsDir -Force }
}
$guidesSrc = Join-Path (Split-Path -Parent $repoRoot) 'guides\steam'
if (Test-Path -LiteralPath $guidesSrc) {
    $guidesDst = Join-Path $stage 'guides\steam'
    New-Item -ItemType Directory -Force -Path $guidesDst | Out-Null
    Copy-Item -Path (Join-Path $guidesSrc '*') -Destination $guidesDst -Force
}

# 4b. Tools the installer runs (windowed display fix).
$toolsDir = Join-Path $stage 'tools'
New-Item -ItemType Directory -Force -Path $toolsDir | Out-Null
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'Set-BZWindowed.ps1') -Destination $toolsDir -Force

# 5. Changelog.
Push-Location $repoRoot
try {
    $log = & git log --date=short --pretty=format:'%h %ad %s' -n 80
    "# OpenShim changelog (generated from the build tree)`r`n`r`n``````" + ($log -join "`r`n") + "`r`n``````" |
        Out-File -FilePath (Join-Path $stage 'CHANGELOG.md') -Encoding utf8
} finally { Pop-Location }

# 6. Installer / uninstaller.
$installBat = @'
@echo off
setlocal
title OpenShim installer
echo.
echo  OpenShim installer - Battlezone 98 Redux
echo  ----------------------------------------
echo  Close the game before continuing.
echo.
set /p GAMEDIR=Game folder (contains battlezone98redux.exe):
if not exist "%GAMEDIR%\battlezone98redux.exe" (
  echo.
  echo  battlezone98redux.exe was not found there. Nothing was copied.
  pause
  exit /b 1
)
echo.
echo  Copying into "%GAMEDIR%" ...
robocopy "%~dp0game" "%GAMEDIR%" /E /COPY:DT /R:1 /W:1 /NFL /NDL /NJH /NJS
if errorlevel 8 (
  echo.
  echo  Copy failed. Check that the game is closed and try again.
  pause
  exit /b 1
)
echo.
echo  Setting the game to windowed mode at the desktop's native resolution ...
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\Set-BZWindowed.ps1" -GameDir "%GAMEDIR%" -Width 1920 -Height 1080
if errorlevel 2 (
  echo.
  echo  Ogre.cfg does not exist yet - launch the game once, then run
  echo  tools\Set-BZWindowed.ps1 -GameDir "%GAMEDIR%" to switch to windowed.
)
echo.
echo  Installed. Launch Battlezone and check logs\openshim.log.
echo  openshim_crash.log should stay 0 bytes.
pause
'@
Set-Content -LiteralPath (Join-Path $stage 'install.bat') -Value $installBat -Encoding ASCII

$uninstallBat = @'
@echo off
setlocal
title OpenShim uninstaller
echo.
echo  Removes OpenShim from a Battlezone 98 Redux folder.
echo.
set /p GAMEDIR=Game folder (contains battlezone98redux.exe):
if not exist "%GAMEDIR%\battlezone98redux.exe" (
  echo  battlezone98redux.exe was not found there.
  pause
  exit /b 1
)
set /p CONFIRM=Type YES to remove winmm.dll, bzloader.dll, plugins\openshim.dll and openshim\ :
if /i not "%CONFIRM%"=="YES" (
  echo  Cancelled.
  pause
  exit /b 0
)
del /q "%GAMEDIR%\winmm.dll" 2>nul
del /q "%GAMEDIR%\bzloader.dll" 2>nul
del /q "%GAMEDIR%\plugins\openshim.dll" 2>nul
rmdir /s /q "%GAMEDIR%\openshim" 2>nul
echo  Done. The game is back to stock.
pause
'@
Set-Content -LiteralPath (Join-Path $stage 'uninstall.bat') -Value $uninstallBat -Encoding ASCII

# 7. INSTALL.txt.
$settingsLines = @(
  '  ExtendedUnitCap = 1          build past the 10 unit slots; extras on page 2 (Alt,',
  '                               row reads "Change Page"; "PAGE 2/2" chip; Ctrl+2 selects)',
  '  ExtendedBuildingCap = 1      build past 10 of every structure; extras slotless, the',
  '                               barracks/silo/pad checks still see them',
  '  AIPlanScale = 5              AI builds 5x its .aip plan (2..5 in Options; 1 = stock)',
  '  PilotRegen = 1               pilots trickle to the team limit, per barracks',
  '  PilotRegenSeconds = 20       seconds per pilot per barracks',
  '  ScrapRegen = 1               scrap trickles to the cap, per geyser in use',
  '  ScrapRegenSeconds = 20       seconds per scrap per geyser (recycler/factory/armory)',
  '  ScrapRegenGeyserRadius = 60  "in use" distance in metres',
  '  StartScrap = 300             instant-action starting scrap'
)
$installText = @"
OpenShim $version - install package
Built $(Get-Date -Format 'yyyy-MM-dd HH:mm')

QUICK INSTALL
  1. Close Battlezone 98 Redux.
  2. Double-click install.bat and give it the game folder (the one with
     battlezone98redux.exe), or copy the CONTENTS of game\ into that folder
     yourself and merge/overwrite.
  3. Launch the game. logs\openshim.log lists the features;
     logs\openshim_crash.log should stay 0 bytes.
  install.bat also switches the game to WINDOWED mode at 1920x1080 (Ogre.cfg,
  backup kept as Ogre.cfg.openshim.bak). The panel's native 4K mode made Redux
  crash, so the safe size is the default; change it in the game's video options,
  or run tools\Set-BZWindowed.ps1 -GameDir <folder> -Width <w> -Height <h>.

WHAT GOES WHERE (inside game\)
  winmm.dll                     load-chain entry
  bzloader.dll                  plugin host
  plugins\openshim.dll          the shim itself
  openshim\patches.json         addresses + guard bytes the DLL asks for by name
  openshim\early_addresses.ini  early-binding addresses
  openshim\OpenShimAssets.ini   asset manifest
  openshim\openshim.ini         settings (this build ships the tested set)
  openshim\renderer\enhanced\   119 renderer resources (resources.version=6)
  openshim\ui\                  28 UI tiles for the settings screens

SETTINGS THIS BUILD WAS TESTED WITH (openshim.ini)
$($settingsLines -join "`r`n")
  Everything is also in Options > Gameplay > OpenShim Features.

OTHER FOLDERS
  docs\        feature documents (caps, page 2, AI plan scale, regen, rally, RTS)
  guides\      archived Steam mapmaking guides
  source\      OpenShim-source.zip - unzip, open Plugin_OpenShim.vcxproj (VS2022,
               Win32, Release), build, then scripts\Package-OpenShim.ps1 to repackage
  CHANGELOG.md commit history of this build

UNINSTALL
  Double-click uninstall.bat (asks for confirmation), or delete winmm.dll,
  bzloader.dll, plugins\openshim.dll and the openshim folder.

NOTES
  - The shim targets Battlezone 98 Redux 2.2.301. Patches whose guard bytes do not
    match another build are skipped and logged; the game keeps running.
  - Never split the set: patches.json and early_addresses.ini must match the DLL.
"@
Set-Content -LiteralPath (Join-Path $stage 'INSTALL.txt') -Value $installText -Encoding ASCII

# 8. Zip.
$zipPath = Join-Path $OutDir ("$stageName.zip")
if (Test-Path -LiteralPath $zipPath) { Remove-Item -LiteralPath $zipPath -Force }
Compress-Archive -Path (Join-Path $stage '*') -DestinationPath $zipPath -CompressionLevel Optimal

$zip = Get-Item -LiteralPath $zipPath
Write-Host ('packaged {0}' -f $zipPath)
Write-Host ('  version        {0}' -f $version)
Write-Host ('  game files     {0}' -f @(Get-ChildItem -LiteralPath (Join-Path $stage 'game') -Recurse -File).Count)
Write-Host ('  docs           {0} file(s)' -f @(Get-ChildItem -LiteralPath $docsDir -File).Count)
Write-Host ('  source         {0:N0} bytes' -f (Get-Item -LiteralPath (Join-Path $sourceDir 'OpenShim-source.zip')).Length)
Write-Host ('  package size   {0:N0} bytes' -f $zip.Length)
Write-Host ('  sha256         {0}' -f (Get-FileHash -Algorithm SHA256 -LiteralPath $zipPath).Hash)
