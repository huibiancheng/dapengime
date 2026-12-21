@echo off
rem ---------------------------------------------------------------------
rem Dapeng IME regression suite
rem   builds test_regress.exe from test\ and runs every assertion.
rem   exit code 0 = all pass, 1 = something broke.
rem NOTE: keep comments ASCII only -- cmd decodes .bat as GBK, and a
rem       half truncated Chinese char at line end swallows the newline.
rem ---------------------------------------------------------------------
setlocal
cd /d "%~dp0."

set "ROOT=%~dp0.."
set "OUT=%ROOT%\build"
set "GXX=g++"

where g++ >nul 2>nul
if errorlevel 1 (
    if exist "%LOCALAPPDATA%\Microsoft\WinGet\Packages\BrechtSanders.WinLibs.POSIX.MSVCRT_Microsoft.Winget.Source_8wekyb3d8bbwe\mingw64\bin\g++.exe" set "GXX=%LOCALAPPDATA%\Microsoft\WinGet\Packages\BrechtSanders.WinLibs.POSIX.MSVCRT_Microsoft.Winget.Source_8wekyb3d8bbwe\mingw64\bin\g++.exe"
)
if "%GXX%"=="g++" (
    where g++ >nul 2>nul
    if errorlevel 1 (
        echo [ERROR] g++ not found. Install WinLibs MinGW-w64 or add g++.exe to PATH.
        exit /b 1
    )
)

if not exist "%OUT%" mkdir "%OUT%"

echo [1/2] Building test_regress.exe ...
"%GXX%" -std=c++17 -O2 -I"%ROOT%\core\include" ^
    "%~dp0test_regress.cpp" ^
    "%ROOT%\core\src\ime_fst.cpp" "%ROOT%\core\src\ime_core.cpp" "%ROOT%\core\src\ime_session.cpp" ^
    "%ROOT%\core\src\ime_t9.cpp" "%ROOT%\core\src\ime_emoji.cpp" ^
    "%ROOT%\core\src\ime_user_trie.cpp" "%ROOT%\core\src\ime_config.cpp" ^
    "%ROOT%\core\src\ime_tables.cpp" "%ROOT%\core\src\ime_fuzzy.cpp" ^
    "%ROOT%\core\src\ime_sentence.cpp" "%ROOT%\core\src\ime_query.cpp" ^
    "%ROOT%\core\src\ime_query_t9.cpp" ^
    -o "%OUT%\test_regress.exe" -static ^
    -lole32 -luser32 -ladvapi32
if errorlevel 1 exit /b 1

echo [2/2] Running regression suite ...
"%OUT%\test_regress.exe" "%ROOT%\data" %*
exit /b %errorlevel%
