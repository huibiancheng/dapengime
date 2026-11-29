@echo off
rem ============================================================
rem  大鹏输入法 一键更新（新图标）
rem  双击本文件 -> UAC 点「是」-> 自动装到 C:\Program Files\DapengIme
rem  -> 重启资源管理器让新图标常显在任务栏
rem ============================================================
setlocal
set "HERE=%~dp0"
echo.
echo  [1/3] 请求管理员权限安装...
powershell -NoProfile -ExecutionPolicy Bypass -Command "Start-Process -FilePath '%HERE%ime_setup.exe' -ArgumentList '/install' -WorkingDirectory '%HERE%' -Verb RunAs -Wait"
if errorlevel 1 (
    echo  提权失败或被取消，安装未完成。
    pause
    exit /b 1
)
echo  [2/3] 等待安装写入与托盘启动...
timeout /t 4 /nobreak >nul
echo  [3/3] 重启资源管理器，让大鹏图标常显...
taskkill /f /im explorer.exe >nul 2>nul
timeout /t 2 /nobreak >nul
start "" explorer.exe
echo.
echo  完成。任务栏右侧应出现金色大鹏图标（右键可打开配置）。
echo.
pause
