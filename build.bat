@echo off
chcp 65001 >nul
setlocal

echo ============================================
echo   IME Core 构建脚本 (MSVC)
echo ============================================

where cl >nul 2>nul
if not errorlevel 1 goto HAVE_COMPILER
where g++ >nul 2>nul
if not errorlevel 1 goto HAVE_COMPILER
echo [错误] 未找到 cl.exe 或 g++。
echo 核心引擎可用 MinGW (g++) 或 MSVC (cl) 编译；TSF 外壳仍需 MSVC + Windows SDK。
echo 装好编译器后确保它在 PATH 中，再运行本脚本。
exit /b 1
:HAVE_COMPILER

set ROOT=%~dp0
set INC=%ROOT%core\include
set SRC=%ROOT%core\src
set TOOLS=%ROOT%tools
set TEST=%ROOT%test
set OUT=%ROOT%build
if not exist "%OUT%" mkdir "%OUT%"

echo [1/4] 转换开源词库（若已有 lexicon.txt 可跳过）...
if not exist "%ROOT%data\lexicon.txt" (
    python "%TOOLS%\convert_lexicon.py" "%ROOT%data" "%ROOT%data\lexicon.txt"
    if errorlevel 1 exit /b 1
)

echo [2/4] 编译 build_dict...
cl /nologo /EHsc /O2 /I"%INC%" ^
   "%TOOLS%\build_dict.cpp" "%SRC%\ime_fst.cpp" ^
   /Fe:"%OUT%\build_dict.exe"
if errorlevel 1 exit /b 1

echo [3/4] 用 C++ 构建词典（验证与 Python 版格式一致）...
"%OUT%\build_dict.exe" "%ROOT%data\lexicon.txt" ^
   "%ROOT%data\base.fst" "%ROOT%data\keys.bin" "%ROOT%data\candidates.bin"
if errorlevel 1 exit /b 1

echo [4/4] 编译测试程序...
cl /nologo /EHsc /O2 /I"%INC%" ^
   "%TEST%\test_core.cpp" "%SRC%\ime_fst.cpp" "%SRC%\ime_core.cpp" "%SRC%\ime_session.cpp" ^
   "%SRC%\ime_t9.cpp" "%SRC%\ime_emoji.cpp" "%SRC%\ime_user_trie.cpp" "%SRC%\ime_config.cpp" ^
   "%SRC%\ime_tables.cpp" "%SRC%\ime_fuzzy.cpp" "%SRC%\ime_sentence.cpp" ^
   "%SRC%\ime_query.cpp" "%SRC%\ime_query_t9.cpp" ^
   /Fe:"%OUT%\test_core.exe"
if errorlevel 1 exit /b 1

echo.
echo 完成。运行测试：
echo   "%OUT%\test_core.exe" "%ROOT%data\base.fst" "%ROOT%data\keys.bin" "%ROOT%data\candidates.bin"
endlocal
