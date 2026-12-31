@echo off
setlocal
cd /d "%~dp0."

set "ROOT=%~dp0..\.."
set "OUT=%~dp0build"
set "PKG=%~dp0release"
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
if not exist "%PKG%" mkdir "%PKG%"

rem --- [0/5] Flutter settings app -------------------------------------------
rem release\settings is a build artifact (gitignored). Rebuild it from the
rem current apps\settings sources every time, otherwise the package silently
rem ships a stale settings UI.
set "FLUTTER_BAT="
if defined FLUTTER_HOME if exist "%FLUTTER_HOME%\bin\flutter.bat" set "FLUTTER_BAT=%FLUTTER_HOME%\bin\flutter.bat"
if not defined FLUTTER_BAT if exist "C:\dev\flutter\flutter\bin\flutter.bat" set "FLUTTER_BAT=C:\dev\flutter\flutter\bin\flutter.bat"
if not defined FLUTTER_BAT where flutter.bat >nul 2>nul && set "FLUTTER_BAT=flutter.bat"
if defined FLUTTER_BAT (
    echo [0/5] Building Flutter settings app...
    call "%ROOT%\apps\settings\build_windows.bat"
    if errorlevel 1 exit /b 1
) else (
    if not exist "%PKG%\settings\dapeng_settings.exe" (
        echo [ERROR] settings app missing and flutter not found.
        echo         Set FLUTTER_HOME or run apps\settings\build_windows.bat first.
        exit /b 1
    )
    echo [WARN] flutter not found - reusing existing release\settings, may be stale!
)

rem --- On-device neural reranker (onnxruntime): hard dependency ----------
rem Rerank is compiled in on every platform; ort headers + import lib are
rem required. Fetch them with tools\fetch_onnxruntime_windows.bat, or set
rem ORT_DEV=<prefix> pointing at include/ + lib/ onnxruntime.lib.
set "ORT_ROOT=%~dp0..\..\platforms\windows\onnxruntime"
if defined ORT_DEV set "ORT_ROOT=%ORT_DEV%"
if not exist "%ORT_ROOT%\include\onnxruntime\onnxruntime_cxx_api.h" goto no_ort
if not exist "%ORT_ROOT%\lib\onnxruntime.lib" goto no_ort
set "ORT_INC=-I%ORT_ROOT%\include"
set "RERANK_LIBS=%ORT_ROOT%\lib\onnxruntime.lib"
echo [INFO] neural rerank compiled in (onnxruntime: %ORT_ROOT%)
goto ort_done
:no_ort
echo [ERROR] onnxruntime not found - rerank is a hard dependency.
echo         Run tools\fetch_onnxruntime_windows.bat first.
exit /b 1
:ort_done

echo [1/5] Compiling TSF DLL...
"%GXX%" -std=c++17 -O2 -DUNICODE -D_UNICODE ^
    -I"%ROOT%\core\include" %ORT_INC% ^
    tsf_ime.cpp langbar_item.cpp ^
    "%ROOT%\core\src\ime_fst.cpp" "%ROOT%\core\src\ime_core.cpp" "%ROOT%\core\src\ime_session.cpp" ^
    "%ROOT%\core\src\ime_t9.cpp" "%ROOT%\core\src\ime_emoji.cpp" "%ROOT%\core\src\ime_english.cpp" "%ROOT%\core\src\ime_pro.cpp" ^
    "%ROOT%\core\src\ime_user_trie.cpp" "%ROOT%\core\src\ime_config.cpp" ^
    "%ROOT%\core\src\ime_tables.cpp" "%ROOT%\core\src\ime_fuzzy.cpp" ^
    "%ROOT%\core\src\ime_sentence.cpp" "%ROOT%\core\src\ime_query.cpp" ^
    "%ROOT%\core\src\ime_query_t9.cpp" "%ROOT%\core\src\ime_rerank.cpp" ^
    tsf_ime.def ^
    -shared -o "%OUT%\ime_tsf.dll" ^
    -static ^
    -lole32 -loleaut32 -luuid -luser32 -lgdi32 -ladvapi32 -lshell32 %RERANK_LIBS%
if errorlevel 1 exit /b 1

echo [2/5] Compiling tray app (dapeng_tray.exe)...
set "WRES=windres"
for %%I in ("%GXX%") do if not "%%~dpI"=="" if exist "%%~dpIwindres.exe" set "WRES=%%~dpIwindres.exe"
set "RES_OBJ="
if exist "%OUT%\dapeng_res.o" del "%OUT%\dapeng_res.o" >nul 2>nul
"%WRES%" dapeng.rc -O coff -o "%OUT%\dapeng_res.o" && set "RES_OBJ=%OUT%\dapeng_res.o"
if not defined RES_OBJ echo [WARN] windres failed - tray will fall back to the drawn icon.
"%GXX%" -std=c++17 -O2 -municode -mwindows ^
    -DUNICODE -D_UNICODE ^
    -I"%ROOT%\core\include" ^
    tray_app.cpp "%ROOT%\core\src\ime_config.cpp" "%RES_OBJ%" ^
    -o "%PKG%\dapeng_tray.exe" ^
    -static ^
    -lole32 -luser32 -lgdi32 -ladvapi32 -lshell32
if errorlevel 1 exit /b 1

echo [3/5] Compiling setup exe (GUI wizard)...
"%GXX%" -std=c++17 -O2 -mwindows ^
    ime_setup.cpp ^
    -o "%PKG%\ime_setup.exe" ^
    -static ^
    -lole32 -loleaut32 -luuid -luser32 -lgdi32 -ladvapi32 -lshlwapi -lshell32 -lcomctl32
if errorlevel 1 exit /b 1

"%GXX%" -std=c++17 -O2 -municode ^
    test_setup.cpp -o "%OUT%\test_setup.exe" -static -ladvapi32
if errorlevel 1 exit /b 1

"%GXX%" -std=c++17 -O2 -municode ^
    test_langbar.cpp -o "%OUT%\test_langbar.exe" -static -lole32 -loleaut32 -luuid
if errorlevel 1 exit /b 1

echo [4/5] Copying dictionaries...
copy /Y "%ROOT%\data\base.fst"       "%PKG%\base.fst"       >nul
copy /Y "%ROOT%\data\keys.bin"       "%PKG%\keys.bin"       >nul
copy /Y "%ROOT%\data\candidates.bin" "%PKG%\candidates.bin" >nul
if exist "%ROOT%\data\abbrev.bin" copy /Y "%ROOT%\data\abbrev.bin" "%PKG%\abbrev.bin" >nul
if exist "%ROOT%\data\initial.bin" copy /Y "%ROOT%\data\initial.bin" "%PKG%\initial.bin" >nul
rem Emoji data; core derives <cand dir>/emoji.bin and skips it when absent.
if exist "%ROOT%\data\emoji.bin" copy /Y "%ROOT%\data\emoji.bin" "%PKG%\emoji.bin" >nul
rem Word-pair collocations from corpus stats (zhongguo -> renmin), used by
rem the initial-letter sentence decoder. Optional: core skips it when absent.
if exist "%ROOT%\data\word_bigram.bin" copy /Y "%ROOT%\data\word_bigram.bin" "%PKG%\word_bigram.bin" >nul
rem Trigram collocations for sentence n-best rerank; optional (core falls back to bigram only)
if exist "%ROOT%\data\word_trigram.bin" copy /Y "%ROOT%\data\word_trigram.bin" "%PKG%\word_trigram.bin" >nul
rem Corpus unigram frequencies for sentence decoding; optional (core falls back to dictionary weights)
if exist "%ROOT%\data\word_unigram.bin" copy /Y "%ROOT%\data\word_unigram.bin" "%PKG%\word_unigram.bin" >nul
rem Ship precompiled seed (.bin): mmap at startup, ime_open 0.3 ms vs 42 ms text parse
if exist "%ROOT%\data\bigram_seed.bin" copy /Y "%ROOT%\data\bigram_seed.bin" "%PKG%\bigram_seed.bin" >nul
if exist "%ROOT%\data\bigram_seed.bin" if exist "%PKG%\bigram_seed.txt" del "%PKG%\bigram_seed.txt" >nul
if not exist "%ROOT%\data\bigram_seed.bin" if exist "%ROOT%\data\bigram_seed.txt" copy /Y "%ROOT%\data\bigram_seed.txt" "%PKG%\bigram_seed.txt" >nul
rem Neural reranker model: engine loads <cand dir>\reranker (compiled in on
rem every platform); when absent the runtime degrades gracefully (no rerank).
if exist "%ROOT%\models\reranker-8m\lm_step.ort" (
    if not exist "%PKG%\reranker" mkdir "%PKG%\reranker"
    copy /Y "%ROOT%\models\reranker-8m\lm_step.ort" "%PKG%\reranker\" >nul
    copy /Y "%ROOT%\models\reranker-8m\model.json"  "%PKG%\reranker\" >nul
    copy /Y "%ROOT%\models\reranker-8m\vocab.json"  "%PKG%\reranker\" >nul
)
rem onnxruntime DLL next to the engine DLL (rerank is always compiled in).
if exist "%ORT_ROOT%\lib\onnxruntime.dll" copy /Y "%ORT_ROOT%\lib\onnxruntime.dll" "%PKG%\" >nul
copy /Y "%OUT%\ime_tsf.dll"          "%PKG%\ime_tsf.dll"    >nul

echo [5/5] Creating launchers...
> "%PKG%\install.bat" echo @echo off
>>"%PKG%\install.bat" echo "%%~dp0ime_setup.exe" /install
> "%PKG%\uninstall.bat" echo @echo off
>>"%PKG%\uninstall.bat" echo "%%~dp0ime_setup.exe" /uninstall

echo.
echo Done.
echo   Release package: %PKG%
echo   Files: ime_setup.exe + ime_tsf.dll + dapeng_tray.exe + dictionaries + emoji + launchers
echo.
echo Usage:
echo   Double-click ime_setup.exe for GUI wizard, or use /install /uninstall /dryrun.
echo   All files must stay together in the release folder.
endlocal
