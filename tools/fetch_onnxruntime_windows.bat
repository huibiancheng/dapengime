@echo off
rem Download Windows onnxruntime for the optional neural reranker
rem (not committed; same weak-isolation pattern as the Linux/Android builds).
rem
rem   platforms\windows\onnxruntime\include\onnxruntime\*.h
rem   platforms\windows\onnxruntime\lib\onnxruntime.lib
rem   platforms\windows\onnxruntime\lib\onnxruntime.dll
rem
rem Source: GitHub Releases onnxruntime-win-x64 (MIT license).
rem Version aligned with the Linux deb / Android builds (1.32.0).
rem Override: set ORT_URL=<zip url> before calling, or edit ORT_VER below.
rem
rem Usage: tools\fetch_onnxruntime_windows.bat
setlocal
set "ROOT=%~dp0.."
set "ORT_VER=1.32.0"
set "DST=%ROOT%\platforms\windows\onnxruntime"
if not defined ORT_URL set "ORT_URL=https://github.com/microsoft/onnxruntime/releases/download/v%ORT_VER%/onnxruntime-win-x64-%ORT_VER%.zip"

set "ZIP=%TEMP%\ort-win-x64.zip"
echo [ort] downloading %ORT_URL% ...
powershell -NoProfile -ExecutionPolicy Bypass -Command "[Net.ServicePointManager]::SecurityProtocol=[Net.SecurityProtocolType]::Tls12; Invoke-WebRequest -Uri '%ORT_URL%' -OutFile '%ZIP%' -UseBasicParsing"
if errorlevel 1 (
    echo [ort] download failed: %ORT_URL%
    echo [ort] try a mirror: set ORT_URL=... then rerun, or copy the zip manually.
    exit /b 1
)

set "TMPD=%TEMP%\ort-extract"
if exist "%TMPD%" rmdir /s /q "%TMPD%"
mkdir "%TMPD%"
echo [ort] extracting ...
tar -xf "%ZIP%" -C "%TMPD%"
if errorlevel 1 (
    echo [ort] extraction failed (tar error %errorlevel%)
    exit /b 1
)

rem Zip layout: onnxruntime-win-x64-<ver>\{include,lib}
set "SRC=%TMPD%\onnxruntime-win-x64-%ORT_VER%"
if not exist "%SRC%\include\onnxruntime\onnxruntime_cxx_api.h" (
    rem Fall back: find the extracted root regardless of version folder name
    for /d %%D in ("%TMPD%\onnxruntime-win-x64-*") do set "SRC=%%D"
)
if not exist "%SRC%\include\onnxruntime\onnxruntime_cxx_api.h" (
    echo [ort] unexpected zip layout - headers not found under %SRC%
    exit /b 1
)

if not exist "%DST%" mkdir "%DST%"
if not exist "%DST%\lib" mkdir "%DST%\lib"
xcopy /E /I /Y /Q "%SRC%\include" "%DST%\include\" >nul
copy /Y "%SRC%\lib\onnxruntime.lib" "%DST%\lib\" >nul
copy /Y "%SRC%\lib\onnxruntime.dll" "%DST%\lib\" >nul
if errorlevel 1 (
    echo [ort] copy failed
    exit /b 1
)

del /q "%ZIP%" >nul 2>nul
rmdir /s /q "%TMPD%" >nul 2>nul
echo [ort] done: %DST%
echo [ort] rerun platforms\windows\build_ts.bat to compile the reranker in.
endlocal