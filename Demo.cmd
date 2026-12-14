@echo off
cd /d "%~dp0"
powershell.exe -NoProfile -File "%~dp0Demo.ps1"
echo.
pause
