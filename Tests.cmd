@echo off
cd /d "%~dp0"
where py >nul 2>nul
if errorlevel 1 (
    python -X utf8 tests.py
) else (
    py -3 -X utf8 tests.py
)
set "result=%errorlevel%"
echo.
pause
exit /b %result%
