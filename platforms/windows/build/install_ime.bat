@echo off
net session >nul 2>&1
if errorlevel 1 (
  echo Run this script as Administrator.
  exit /b 1
)
regsvr32.exe /s "%~dp0ime_tsf.dll"
echo Registered. Sign out and back in, then add "Local Pinyin IME" in language settings.
