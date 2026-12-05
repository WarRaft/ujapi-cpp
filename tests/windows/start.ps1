# The game started in the VM's desktop session (a scheduled task), with a
# map whose folder and name are Cyrillic: -loadfile "Maps\Тест\Карта.w3m".
# start.ps1 ujapi: through ujapi.exe; start.ps1 plain: war3.exe alone;
# start.ps1 menu: through ujapi.exe to the menu (the map list).
param([string]$Mode = 'ujapi')
$game = 'C:\Games\WC3'
Get-Process war3 -ErrorAction SilentlyContinue | Stop-Process -Force
Start-Sleep -Milliseconds 500
New-Item -ItemType Directory -Force "$game\Maps\Тест" | Out-Null
Copy-Item "$game\Maps\Melee\(2)BootyBay.w3m" "$game\Maps\Тест\Карта.w3m" -Force
Remove-Item C:\Games\ujapi\ujapi.log -ErrorAction SilentlyContinue
if ($Mode -eq 'plain') {
    Start-Process "$game\war3.exe" -WorkingDirectory $game -ArgumentList '-window', '-loadfile', '"Maps\Тест\Карта.w3m"'
} elseif ($Mode -eq 'menu') {
    Start-Process C:\Games\ujapi\ujapi.exe -WorkingDirectory C:\Games\ujapi -ArgumentList $game, '-window'
} else {
    Start-Process C:\Games\ujapi\ujapi.exe -WorkingDirectory C:\Games\ujapi -ArgumentList $game, '-window', '-loadfile', '"Maps\Тест\Карта.w3m"'
}
