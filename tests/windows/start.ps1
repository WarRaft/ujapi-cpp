# The game started in the VM's desktop session (a scheduled task), with a
# map whose folder and name are Cyrillic: -loadfile "Maps\Тест\Карта.w3m".
# start.ps1 ujapi: through ujapi.exe; start.ps1 plain: war3.exe alone;
# start.ps1 menu: through ujapi.exe to the menu (the map list). The map
# copied there (its extension kept): the second argument (Maps\Melee's,
# or a path under Maps), else BootyBay. The third: a Vulkan driver's .json,
# the only one the loader is given (VK_DRIVER_FILES), if any.
param([string]$Mode = 'ujapi', [string]$Map = '(2)BootyBay.w3m', [string]$VkIcd = '')
if ($VkIcd) { $env:VK_DRIVER_FILES = $VkIcd }
$game = 'C:\Games\WC3'
Get-Process war3 -ErrorAction SilentlyContinue | Stop-Process -Force
Start-Sleep -Milliseconds 500
New-Item -ItemType Directory -Force "$game\Maps\Тест" | Out-Null
$ext = [IO.Path]::GetExtension($Map)
$from = if ($Map.Contains('\')) { "$game\Maps\$Map" } else { "$game\Maps\Melee\$Map" }
Get-ChildItem "$game\Maps\Тест" -Filter 'Карта.*' | Remove-Item -Force
Copy-Item $from "$game\Maps\Тест\Карта$ext" -Force
Remove-Item C:\Games\ujapi\ujapi.log -ErrorAction SilentlyContinue
if ($Mode -eq 'plain') {
    Start-Process "$game\war3.exe" -WorkingDirectory $game -ArgumentList '-window', '-loadfile', "`"Maps\Тест\Карта$ext`""
} elseif ($Mode -eq 'menu') {
    Start-Process C:\Games\ujapi\ujapi.exe -WorkingDirectory C:\Games\ujapi -ArgumentList $game, '-window'
} else {
    Start-Process C:\Games\ujapi\ujapi.exe -WorkingDirectory C:\Games\ujapi -ArgumentList $game, '-window', '-loadfile', "`"Maps\Тест\Карта$ext`""
}
