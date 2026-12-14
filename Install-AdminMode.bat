@echo off
chcp 936 >nul 2>&1
title MemTuner 管理员模式部署
setlocal

rem ============================================================
rem  第 0 步：自动检测并申请管理员权限（全部自动，只需点一次"是"）
rem ============================================================
whoami /groups 2>nul | findstr /C:"S-1-16-12288" >nul
if %errorlevel% NEQ 0 (
    echo.
    echo   本脚本需要管理员权限，正在弹出 UAC 授权窗口...
    echo   请在窗口里点击 [ 是 ]，之后会自动继续。
    echo.
    set "SCRIPT_FILE=%~f0"
    powershell -NoProfile -Command "Start-Process -FilePath $env:SCRIPT_FILE -Verb RunAs"
    exit /b
)

set "EXE=%~dp0MemTuner.exe"
set RUNKEY=HKCU\Software\Microsoft\Windows\CurrentVersion\Run

echo ============================================================
echo    MemTuner 管理员模式部署
echo    （已获得管理员权限，深度清理将解锁）
echo ============================================================
echo.

echo [1/5] 检查程序文件...
if not exist "%EXE%" (
    echo    [失败] 找不到 "%EXE%"
    echo    请确认 MemTuner 目录是否被移动或删除。
    goto :end
)
echo    [通过] 程序文件存在。
echo.

echo [2/5] 创建开机自启计划任务（最高权限，开机不弹 UAC）...
"%EXE%" --install-task
echo.

echo [3/5] 验证计划任务是否真的创建成功...
schtasks /Query /TN "MemTuner" >nul 2>&1
if %errorlevel% NEQ 0 (
    echo    [失败] 计划任务 MemTuner 不存在，创建未成功。
    echo    可能原因：系统策略禁用计划任务 / 安全软件拦截。
    echo    截图本窗口发给我即可。
    goto :end
)
echo    [通过] 计划任务已存在。
echo.
echo    ---------- 任务详情 ----------
schtasks /Query /TN "MemTuner" /FO LIST /V | findstr /I /C:"任务名" /C:"TaskName" /C:"运行方式" /C:"Run As" /C:"最高" /C:"Highest" /C:"要运行的任务" /C:"Task To Run"
echo    ------------------------------
echo.

echo [4/5] 移除普通权限的注册表自启项（避免开机启动两个实例）...
"%EXE%" --uninstall >nul 2>&1
reg delete "%RUNKEY%" /v "MemTuner" /f >nul 2>&1
reg query "%RUNKEY%" /v "MemTuner" >nul 2>&1
if %errorlevel% EQU 0 (
    echo    [警告] 注册表项仍存在，但不影响使用。
) else (
    echo    [通过] 注册表自启项已移除。
)
echo.

echo [5/5] 停掉旧实例，并以管理员权限立即启动...
"%EXE%" --stop >nul 2>&1
timeout /t 2 /nobreak >nul
start "MemTuner" "%EXE%" --tray
timeout /t 3 /nobreak >nul
tasklist /FI "IMAGENAME eq MemTuner.exe" | findstr /I "MemTuner.exe" >nul
if %errorlevel% EQU 0 (
    echo    [通过] MemTuner 已在后台运行。
) else (
    echo    [警告] 未检测到 MemTuner 进程，请手动双击 MemTuner.exe。
)
echo.

echo ============================================================
echo    部署完成
echo.
echo    - 开机后 MemTuner 会自动以管理员权限启动并做一次清理
echo    - 托盘图标在任务栏右下角，看不到请点 ^ 展开区
echo    - 日志: "%~dp0MemTuner.log"
echo.
echo    建议现在跑一次「查看状态.bat」确认管理员权限为"是"。
echo ============================================================

:end
echo.
pause
endlocal
exit /b
