@echo off
net session >nul 2>&1
if errorlevel 1 (
  echo Run this script as Administrator.
  exit /b 1
)
regsvr32.exe /u /s "%~dp0ime_tsf.dll"
echo Unregistered.
