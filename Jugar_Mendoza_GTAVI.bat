@echo off
setlocal
cd /d "%~dp0"

if not "%MENDOZA_SKIP_PRELAUNCH%"=="1" (
    if exist "%~dp0tools\Mendoza_GTAVI_Prelaunch.ps1" (
        powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\Mendoza_GTAVI_Prelaunch.ps1" -BakePso
    )
)

set MENDOZA_SKIP_PRELAUNCH=1
"%~dp0mendoza_launcher.exe" %*
endlocal
