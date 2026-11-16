@ECHO OFF
TITLE HITMAN 3 (second player)
set "P2=%~dp0"
set "PEACOCK=%P2%..\..\peacock\Peacock"

rem Each Wine prefix runs its own game process, so it needs its own patcher.
start "" /low /d "%PEACOCK%" "%PEACOCK%\PeacockPatcher.exe" --domain 127.0.0.1:3000

cd /d "%P2%"
steamclient_loader_x64.exe

:waitStart
ping -n 3 127.0.0.1 >nul
tasklist /fi "imagename eq HITMAN3.exe" | find /i "HITMAN3.exe" >nul
if errorlevel 1 goto waitStart

:waitProcess
ping -n 3 127.0.0.1 >nul
tasklist /fi "imagename eq HITMAN3.exe" | find /i "HITMAN3.exe" >nul
if not errorlevel 1 goto waitProcess

taskkill /F /im "PeacockPatcher.exe" >nul 2>&1
exit
