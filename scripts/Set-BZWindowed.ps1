# Switches Battlezone 98 Redux to windowed mode at the desktop resolution.
#
# The game keeps its display mode in Ogre.cfg (one section per render
# subsystem). This edits every section in place:
#   Full Screen=Yes        -> Full Screen=No
#   Video Mode=<w> x <h>   -> Video Mode=<desktop w> x <desktop h> (+ any suffix)
# A backup is written once as Ogre.cfg.openshim.bak. If Ogre.cfg does not exist
# yet (the game writes it on its first launch) nothing is changed and the caller
# is told to run this again after that first launch.
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$GameDir,
    # Force a window size. Without them the game's existing Video Mode is kept:
    # Redux crashed at 3840x2160 on at least one 4K desktop, so the installer
    # passes 1920x1080 by default rather than the panel's native mode.
    [int]$Width = 0,
    [int]$Height = 0
)

$ErrorActionPreference = 'Stop'
$cfg = Join-Path $GameDir 'Ogre.cfg'
if (-not (Test-Path -LiteralPath $cfg)) {
    Write-Host "  Ogre.cfg not found yet in $GameDir"
    Write-Host '  Launch the game once (it writes Ogre.cfg), then run this again for windowed mode.'
    exit 2
}

# Resolution: only an explicit -Width/-Height changes Video Mode. Without them
# the mode the game already runs is kept and only Full Screen flips, because a
# panel's native mode is not necessarily a mode Redux loads (it crashed at
# 3840x2160 on a 4K desktop and had to be run below that).
$width = $Width
$height = $Height

$lines = Get-Content -LiteralPath $cfg
$changedFullScreen = 0
$changedMode = 0
$out = New-Object System.Collections.Generic.List[string]
foreach ($line in $lines) {
    if ($line -match '^\s*Full\s*Screen\s*=\s*Yes\s*$') {
        $out.Add(($line -replace '(?i)(Full\s*Screen\s*=\s*)Yes', '${1}No'))
        ++$changedFullScreen
        continue
    }
    if ($width -gt 0 -and $line -match '^\s*Video\s*Mode\s*=\s*(?<w>\d+)\s*x\s*(?<h>\d+)(?<tail>.*)$') {
        $tail = $matches['tail']
        $out.Add("Video Mode=$width x $height$tail")
        ++$changedMode
        continue
    }
    $out.Add($line)
}

if ($changedFullScreen -eq 0 -and $changedMode -eq 0) {
    Write-Host '  Ogre.cfg already windowed at the desktop resolution; nothing changed.'
    exit 0
}

$backup = $cfg + '.openshim.bak'
if (-not (Test-Path -LiteralPath $backup)) {
    Copy-Item -LiteralPath $cfg -Destination $backup
}
Set-Content -LiteralPath $cfg -Value $out -Encoding ASCII
Write-Host ("  windowed: Full Screen=No in {0} section(s), Video Mode={1} x {2} in {3} section(s)" -f
    $changedFullScreen, $width, $height, $changedMode)
Write-Host "  backup: $backup"
exit 0
