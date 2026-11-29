@echo off
setlocal
cd /d "%~dp0"

rem Locate flutter: FLUTTER_HOME -> PATH -> common install path
set "FLUTTER="
if defined FLUTTER_HOME if exist "%FLUTTER_HOME%\bin\flutter.bat" set "FLUTTER=%FLUTTER_HOME%\bin\flutter.bat"
if not defined FLUTTER (
    where flutter >nul 2>nul
    if not errorlevel 1 set "FLUTTER=flutter"
)
if not defined FLUTTER if exist "C:\dev\flutter\flutter\bin\flutter.bat" set "FLUTTER=C:\dev\flutter\flutter\bin\flutter.bat"
if not defined FLUTTER (
    echo [ERROR] flutter not found.
    echo         Put flutter in PATH, or set FLUTTER_HOME, or edit this file.
    exit /b 1
)

if not exist "pubspec.yaml" (
    echo [ERROR] pubspec.yaml not found in "%CD%".
    exit /b 1
)

echo [1/3] flutter pub get
call "%FLUTTER%" pub get
if errorlevel 1 exit /b 1

echo [2/3] flutter build windows --release
call "%FLUTTER%" build windows --release
if errorlevel 1 (
    echo.
    echo [ERROR] build failed. Visual Studio with the "Desktop development with C++"
    echo         workload is required for Flutter Windows builds.
    exit /b 1
)

echo [3/3] Copy to platforms\windows\release\settings
set "SRC=%~dp0build\windows\x64\runner\Release"
set "DST=%~dp0..\..\platforms\windows\release\settings"
if not exist "%SRC%\dapeng_settings.exe" (
    echo [ERROR] build output not found: %SRC%
    exit /b 1
)
if exist "%DST%" rmdir /s /q "%DST%"
xcopy /E /I /Y "%SRC%\*" "%DST%\" >nul
if errorlevel 1 exit /b 1

echo.
echo Done.
echo   exe : %DST%\dapeng_settings.exe
endlocal
