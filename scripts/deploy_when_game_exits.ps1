# Deploys the current local build into the game folder as soon as
# battlezone98redux.exe exits. Run detached; logs to %TEMP%\openshim_auto_deploy.txt.
param(
    [string]$GameDir = "D:\SteamLibrary\steamapps\common\Battlezone 98 Redux",
    [string]$Repo = "A:\battlezone-98-redux\reference\OpenShim"
)
$log = Join-Path $env:TEMP "openshim_auto_deploy.txt"
function WLog([string]$m) { "$([DateTime]::Now.ToString('yyyy-MM-dd HH:mm:ss')) $m" | Out-File -Append -Encoding utf8 $log }
WLog "watcher start; waiting for battlezone98redux.exe to exit"
while (Get-Process -Name battlezone98redux -ErrorAction SilentlyContinue) { Start-Sleep -Seconds 5 }
WLog "game exited; deploying"
& "$Repo\scripts\Deploy-OpenShim.ps1" -GameDir $GameDir *>> $log
WLog "deploy finished (exit $LASTEXITCODE)"
