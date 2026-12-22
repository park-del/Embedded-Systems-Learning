@echo off
setlocal

set "LAUNCHER=%~dp0scripts\start_dashboard.ps1"
powershell -NoProfile -ExecutionPolicy Bypass -File "%LAUNCHER%"

if errorlevel 1 (
  echo.
  echo [Gateway] Startup failed. Review the error above and logs under:
  echo %~dp0logs
  pause
  exit /b 1
)

timeout /t 2 /nobreak >nul
