@echo off
rem 把 release\ 目录打包成 dist\dapeng-ime-windows-<VERSION>.zip（Windows 10+ 自带 PowerShell）。
rem 用法：pack_release.bat
setlocal
cd /d "%~dp0"
set /p VERSION=<"..\..\VERSION"
set "SRC=%~dp0release"
set "OUT=%~dp0..\..\dist"
if not exist "%OUT%" mkdir "%OUT%"
set "ZIP=%OUT%\dapeng-ime-windows-%VERSION%.zip"
if not exist "%SRC%\ime_setup.exe" (
    echo [ERROR] release folder not built. Run build_ts.bat first.
    exit /b 1
)
if exist "%ZIP%" del "%ZIP%"
powershell -NoProfile -Command "Compress-Archive -Path '%SRC%\*' -DestinationPath '%ZIP%' -CompressionLevel Optimal"
if errorlevel 1 exit /b 1
echo Packed: %ZIP%
endlocal
