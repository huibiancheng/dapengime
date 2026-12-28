@echo off
rem ---------------------------------------------------------------------------
rem Dapeng IME - full test suite runner (Windows)
rem
rem   [1] compile all core sources once into build\obj
rem   [2] link every test under test\ against those objects
rem   [3] verify data\ against data\manifest.json   (needs python)
rem   [4] test_regress    423 regression assertions (needs data\)
rem   [5] test_config     config module self-check
rem   [6] test_user_trie  user trie snapshot / WAL   (writes build\test_user_trie.dat)
rem   [7] test_learn      learn pipeline, with assertions (temp user file)
rem   [8] test_english    English dict + mixed CN/EN input (fixture, real data, session flow)
rem   [8c] test_alt_split xian/xi'an alt split (default off + DAPENG_ALT_SPLIT=1)
rem   [9] test_core       engine smoke test (empty stdin; crash = fail)
rem   [10] check_builders Python vs C++ builder byte identity (needs python + g++)
rem
rem Exit code 0 = everything passed, 1 = something failed. Every step runs even
rem after an earlier one fails, so one invocation reports every breakage.
rem NOTE: keep this file ASCII-only. cmd decodes .bat with the OEM code page;
rem       a truncated multi-byte char at end of line swallows the newline.
rem ---------------------------------------------------------------------------
setlocal enabledelayedexpansion
cd /d "%~dp0."

set "ROOT=%~dp0.."
set "OUT=%ROOT%\build"
set "GXX=g++"
set "FAIL=0"

where g++ >nul 2>nul
if errorlevel 1 (
    if exist "%LOCALAPPDATA%\Microsoft\WinGet\Packages\BrechtSanders.WinLibs.POSIX.MSVCRT_Microsoft.Winget.Source_8wekyb3d8bbwe\mingw64\bin\g++.exe" set "GXX=%LOCALAPPDATA%\Microsoft\WinGet\Packages\BrechtSanders.WinLibs.POSIX.MSVCRT_Microsoft.Winget.Source_8wekyb3d8bbwe\mingw64\bin\g++.exe"
)
"%GXX%" --version >nul 2>nul
if errorlevel 1 (
    echo [ERROR] g++ not found. Install MinGW-w64 or add g++.exe to PATH.
    exit /b 1
)

rem Probe a working python. The Microsoft Store stub (0-byte alias) counts as missing.
set "PY="
python -c "import sys" >nul 2>nul && set "PY=python"
if not defined PY ( python3 -c "import sys" >nul 2>nul && set "PY=python3" )

rem --- [1/10] core objects ----------------------------------------------------
if not exist "%OUT%" mkdir "%OUT%"
if not exist "%OUT%\obj" mkdir "%OUT%\obj"

echo [1/10] Compiling core sources ...
set "OBJS="
set "CORE=ime_fst ime_core ime_session ime_t9 ime_emoji ime_english ime_pro ime_user_trie ime_config ime_tables ime_fuzzy ime_sentence ime_query ime_query_t9"
for %%s in (%CORE%) do (
    "%GXX%" -std=c++17 -O2 -I"%ROOT%\core\include" -c "%ROOT%\core\src\%%s.cpp" -o "%OUT%\obj\%%s.obj"
    if errorlevel 1 exit /b 1
    set "OBJS=!OBJS! "%OUT%\obj\%%s.obj""
)

rem --- [2/10] test executables ------------------------------------------------
echo [2/10] Linking test executables ...
for %%t in (test_regress test_config test_user_trie test_learn test_english test_pro test_alt_split test_core) do (
    "%GXX%" -std=c++17 -O2 -I"%ROOT%\core\include" -I"%ROOT%\core\src" -I"%ROOT%\test" "%~dp0%%t.cpp" !OBJS! -o "%OUT%\%%t.exe" -static -lole32 -luser32 -ladvapi32
    if errorlevel 1 exit /b 1
)

rem --- run steps (CWD = repo root: test_user_trie uses relative build\ paths)
cd /d "%ROOT%"

echo [3/10] Manifest check (data\ vs data\manifest.json) ...
if defined PY (
    "%PY%" "%ROOT%\tools\verify_manifest.py" "%ROOT%\data"
    if errorlevel 1 ( set "FAIL=1" ) else ( echo       [OK] )
) else (
    echo       [SKIP] no working python - manifest and builder checks skipped
)

echo [4/10] test_regress (423 regression assertions) ...
"%OUT%\test_regress.exe" "%ROOT%\data" %*
if errorlevel 1 ( set "FAIL=1" ) else ( echo       [OK] )

echo [5/10] test_config ...
"%OUT%\test_config.exe"
if errorlevel 1 ( set "FAIL=1" ) else ( echo       [OK] )

echo [6/10] test_user_trie ...
"%OUT%\test_user_trie.exe"
if errorlevel 1 ( set "FAIL=1" ) else ( echo       [OK] )

echo [7/10] test_learn ...
if exist "%OUT%\test_learn_user.txt" del "%OUT%\test_learn_user.txt"
"%OUT%\test_learn.exe" "%ROOT%\data\base.fst" "%ROOT%\data\keys.bin" "%ROOT%\data\candidates.bin" "%OUT%\test_learn_user.txt"
if errorlevel 1 ( set "FAIL=1" ) else ( echo       [OK] )
del "%OUT%\test_learn_user.txt" 2>nul

echo [8/10] test_english ...
"%OUT%\test_english.exe"
if errorlevel 1 ( set "FAIL=1" ) else ( echo       [OK] )

echo [8b/10] test_pro (专业词库 + 用户词清空) ...
"%OUT%\test_pro.exe"
if errorlevel 1 ( set "FAIL=1" ) else ( echo       [OK] )

echo [8c/10] test_alt_split (default off) ...
set "DAPENG_ALT_SPLIT="
"%OUT%\test_alt_split.exe"
if errorlevel 1 ( set "FAIL=1" ) else ( echo       [OK] )

echo [8d/10] test_alt_split (DAPENG_ALT_SPLIT=1) ...
set "DAPENG_ALT_SPLIT=1"
"%OUT%\test_alt_split.exe"
if errorlevel 1 ( set "FAIL=1" ) else ( echo       [OK] )
set "DAPENG_ALT_SPLIT="

echo [9/10] test_core (smoke) ...
if exist "%OUT%\test_core_user.txt" del "%OUT%\test_core_user.txt"
echo. | "%OUT%\test_core.exe" "%ROOT%\data\base.fst" "%ROOT%\data\keys.bin" "%ROOT%\data\candidates.bin" "%OUT%\test_core_user.txt" >nul
if errorlevel 1 ( set "FAIL=1" ) else ( echo       [OK] )
del "%OUT%\test_core_user.txt" 2>nul

echo [10/10] check_builders (Python vs C++ builder identity) ...
if defined PY (
    "%PY%" "%ROOT%\tools\check_builders.py"
    if errorlevel 1 ( set "FAIL=1" ) else ( echo       [OK] )
) else (
    echo       [SKIP] no working python found
)

echo.
if "%FAIL%"=="1" (
    echo [RESULT] FAILURES detected - see output above
    exit /b 1
)
echo [RESULT] all steps passed
exit /b 0