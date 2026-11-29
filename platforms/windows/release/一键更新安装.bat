@echo off
rem ============================================================
rem  Dapeng IME - one click update
rem  Double click -> click "Yes" on UAC -> installs to
rem  C:\Program Files\DapengIme , then restarts explorer so the
rem  tray icon shows up in the visible area.
rem ============================================================
setlocal
set "HERE=%~dp0"

echo.
echo  [1/4] Stopping running tray...
taskkill /f /im dapeng_tray.exe >nul 2>nul
taskkill /f /im dapeng_settings.exe >nul 2>nul
timeout /t 1 /nobreak >nul

echo  [2/4] Requesting administrator rights to install...
powershell -NoProfile -ExecutionPolicy Bypass -Command "Start-Process -FilePath '%HERE%ime_setup.exe' -ArgumentList '/install' -WorkingDirectory '%HERE%' -Verb RunAs -Wait"
if errorlevel 1 (
    echo  Cancelled or denied.
    pause
    exit /b 1
)

echo  [3/4] Waiting for files to settle...
timeout /t 4 /nobreak >nul

echo  [4/4] Restarting explorer...
taskkill /f /im explorer.exe >nul 2>nul
timeout /t 2 /nobreak >nul
start "" explorer.exe

echo.
echo  Done. A blue phoenix icon should appear on the taskbar.
echo  Right click it to open settings.
echo.
pause
