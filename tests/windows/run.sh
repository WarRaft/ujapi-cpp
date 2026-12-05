#!/bin/sh
# The test in the Windows VM (ssh wc3vm, the game in C:\Games\WC3, see
# README "Testing"): [MAP=<Maps\Melee's map>] run.sh [ujapi|plain]. ujapi.exe, ujapi.dll, type.exe
# copied to C:\Games\ujapi; the game started with a Cyrillic map
# (start.ps1); after it loads, text.txt typed into the chat (type.exe);
# screen shots fetched to build/shot-*.png, ujapi.log to build/.
set -eu
cd "$(dirname "$0")/../.."
MODE=${1:-ujapi}
MAP=${MAP:-(2)BootyBay.w3m}
./build.sh >/dev/null
cmake --build build --target ujapi_type >/dev/null
SSH="ssh -n -o BatchMode=yes -o LogLevel=ERROR wc3vm"
$SSH 'mkdir C:\Games\ujapi 2>nul & taskkill /im war3.exe /f >nul 2>&1 & exit 0'
sleep 1
scp -q -o BatchMode=yes -o LogLevel=ERROR build/ujapi.exe build/ujapi.dll build/type.exe tests/windows/start.ps1 tests/windows/text.txt wc3vm:C:/Games/ujapi/
task() { # task <name> <command>: run in the user's desktop session
    $SSH "schtasks /create /tn $1 /tr \"$2\" /sc once /st 00:00 /it /f >nul 2>&1 & schtasks /run /tn $1 >nul"
}
shot() {
    $SSH 'del C:\Games\shot.png 2>nul'
    task ujapishot 'powershell -NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File C:\Games\shot.ps1'
    sleep 4
    scp -q -o BatchMode=yes -o LogLevel=ERROR wc3vm:C:/Games/shot.png "build/shot-$MODE-$1.png"
}
task ujapistart "powershell -NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File C:\\Games\\ujapi\\start.ps1 $MODE '$MAP'"
sleep 40
shot loaded
task ujapitype 'C:\Games\ujapi\type.exe 500 C:\Games\ujapi\text.txt'
sleep 8
shot chat
scp -q -o BatchMode=yes -o LogLevel=ERROR wc3vm:C:/Games/ujapi/ujapi.log build/ 2>/dev/null && cat build/ujapi.log || echo "no ujapi.log"
$SSH 'taskkill /im war3.exe /f >nul 2>&1 & exit 0'
