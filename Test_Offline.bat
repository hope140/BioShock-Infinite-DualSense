@echo off
setlocal DisableDelayedExpansion
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\Run_Tests.ps1" -Offline
set "TestResult=%errorlevel%"
echo.
pause
exit /b %TestResult%
