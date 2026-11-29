@echo off
chcp 936 >nul
setlocal
set CLSID={7A9E2C34-5B6D-4E8F-9A12-3C4D5E6F7081}
set PROFILE={8B1F4D62-7C3A-4E59-B0D1-6F2A3C4D5E90}

echo.
echo  大鹏输入法 - 任务栏显示修复
echo  ================================
echo.
echo  症状: 删掉其他输入法（如微软拼音）后，任务栏里看不到大鹏输入法。
echo  原因: Windows 重建输入法配置时，把每用户的启用记录和输入指示器
echo        开关一起清掉了。
echo.

reg add "HKCU\Software\Microsoft\CTF\TIP\%CLSID%\LanguageProfile\0x00000804\%PROFILE%" ^
    /v Enable /t REG_DWORD /d 1 /f >nul
if errorlevel 1 (echo  [失败] 写入启用标志失败 & goto end)

reg add "HKCU\Software\Microsoft\CTF\LangBar" /v ShowStatus /t REG_DWORD /d 1 /f >nul
if errorlevel 1 (echo  [失败] 打开输入指示器失败 & goto end)

echo  [OK] 已补回启用标志，已打开任务栏输入指示器

echo  [..] 正在重启 ctfmon
taskkill /f /im ctfmon.exe >nul 2>&1
timeout /t 1 /nobreak >nul
start "" ctfmon.exe
echo  [OK] ctfmon 已重启

echo.
echo  现在看一下任务栏右下角。
echo  如果还是没有，注销一次再登录即可。
echo.

:end
pause
