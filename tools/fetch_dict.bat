@echo off
setlocal enabledelayedexpansion
rem ============================================================
rem  从 GitHub Release 附件获取大鹏输入法词库数据并解压到 data\
rem  （fetch_dict.sh / fetch_dict.py 的 Windows 原生版，不需要 Python）。
rem
rem  词库不进 git 仓库，以 Release 附件分发：
rem    tag:     dicts-v<版本>          （如 dicts-v0.1.23）
rem    assets:  dapeng-dict-v<版本>.zip + .zip.sha256
rem
rem  用法:
rem    tools\fetch_dict.bat [版本] [--force]
rem      版本    词库版本，如 0.1.23（默认读仓库根 VERSION 文件，v 前缀可有可无）
rem      --force 本地已是该版本时也强制重新下载覆盖
rem
rem  依赖: curl.exe 与 tar.exe（Windows 10 1803+ 自带）
rem  注意: 本文件为 UTF-8 编码，echo 输出用英文避免代码页乱码
rem ============================================================

set "ROOT=%~dp0.."
for %%I in ("%ROOT%") do set "ROOT=%%~fI"
set "REPO=huibiancheng/dapengime"

set "VER="
set "FORCE="
:parse_args
if "%~1"=="" goto args_done
if /i "%~1"=="--force" (set "FORCE=1") else (set "VER=%~1")
shift
goto parse_args
:args_done

if not defined VER (
    if not exist "%ROOT%\VERSION" (
        echo [fetch_dict] VERSION file not found, specify a version explicitly
        exit /b 1
    )
    for /f "usebackq delims=" %%v in ("%ROOT%\VERSION") do set "VER=%%v"
)
rem strip optional v/V prefix
if /i "!VER:~0,1!"=="v" set "VER=!VER:~1!"

set "TAG=dicts-v!VER!"
set "NAME=dapeng-dict-v!VER!.zip"
set "BASE=https://github.com/%REPO%/releases/download/!TAG!"
set "MARKER=%ROOT%\data\.dapeng-dict-version"
set "TMP=%TEMP%\dapeng_dict_fetch"

where curl.exe >nul 2>nul
if errorlevel 1 (
    echo [fetch_dict] curl.exe not found; it ships with Windows 10 1803+
    exit /b 1
)

rem fast path: local data already matches this version
if not defined FORCE if exist "%MARKER%" (
    set "MKVER="
    for /f "usebackq delims=" %%m in ("%MARKER%") do if not defined MKVER set "MKVER=%%m"
    if /i "!MKVER!"=="!VER!" (
        echo [fetch_dict] data\ already has dict data v!VER!, skip ^(use --force to re-download^)
        exit /b 0
    )
)

if exist "%TMP%" rd /s /q "%TMP%"
mkdir "%TMP%"

echo [fetch_dict] downloading !TAG!/!NAME! ...
curl.exe -fSL --connect-timeout 30 --max-time 600 --retry 3 -o "%TMP%\%NAME%" "!BASE!/!NAME!"
if errorlevel 1 (
    echo [fetch_dict] download failed: release !TAG! may not exist, check the version
    rd /s /q "%TMP%" 2>nul
    exit /b 1
)
curl.exe -fSL --connect-timeout 30 --max-time 120 --retry 3 -o "%TMP%\%NAME%.sha256" "!BASE!/!NAME!.sha256"
if errorlevel 1 (
    echo [fetch_dict] failed to download the .sha256 checksum file
    rd /s /q "%TMP%" 2>nul
    exit /b 1
)

rem --- SHA256 verify ---
set "EXPECTED="
for /f "usebackq tokens=1" %%h in ("%TMP%\%NAME%.sha256") do set "EXPECTED=%%h"
set "ACTUAL="
for /f "skip=1 delims=" %%h in ('certutil -hashfile "%TMP%\%NAME%" SHA256') do (
    if not defined ACTUAL set "ACTUAL=%%h"
)
if defined ACTUAL set "ACTUAL=!ACTUAL: =!"
if not defined ACTUAL (
    echo [fetch_dict] failed to compute the local SHA256
    rd /s /q "%TMP%" 2>nul
    exit /b 1
)
if /i not "!EXPECTED!"=="!ACTUAL!" (
    echo [fetch_dict] SHA256 mismatch: expected !EXPECTED!
    rd /s /q "%TMP%" 2>nul
    exit /b 1
)
echo [fetch_dict] SHA256 verified

rem --- extract (zip has a data\ prefix; extract to temp, then merge) ---
tar -xf "%TMP%\%NAME%" -C "%TMP%"
if errorlevel 1 (
    echo [fetch_dict] tar extraction failed, falling back to PowerShell
    powershell -NoProfile -Command "Expand-Archive -LiteralPath '%TMP%\%NAME%' -DestinationPath '%TMP%\out' -Force"
    if errorlevel 1 (
        echo [fetch_dict] extraction failed
        rd /s /q "%TMP%" 2>nul
        exit /b 1
    )
    xcopy /e /y /q /i "%TMP%\out" "%TMP%\" >nul
)
if not exist "%TMP%\data\manifest.json" (
    echo [fetch_dict] unexpected archive layout: data\manifest.json not found
    rd /s /q "%TMP%" 2>nul
    exit /b 1
)
if not exist "%ROOT%\data" mkdir "%ROOT%\data"
xcopy /e /y /q /i "%TMP%\data" "%ROOT%\data\" >nul
> "%MARKER%" echo !VER!
echo [fetch_dict] done: dict data v!VER! extracted to %ROOT%\data\
rd /s /q "%TMP%" 2>nul
endlocal