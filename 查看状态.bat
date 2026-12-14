@echo off
chcp 936 >nul 2>&1
title MemTuner 状态检查
set "EXE=%~dp0MemTuner.exe"

echo ============================================================
echo    MemTuner 状态检查
echo ============================================================
echo.

echo [1] 进程
tasklist /FI "IMAGENAME eq MemTuner.exe" /FO LIST
echo.

echo [2] 计划任务（管理员自启）
schtasks /Query /TN "MemTuner" >nul 2>&1
if %errorlevel% EQU 0 (
    echo    已创建
) else (
    echo    未创建  ^<-- 需运行 Install-AdminMode.bat
)
echo.

echo [3] 注册表自启（普通权限入口）
reg query "HKCU\Software\Microsoft\Windows\CurrentVersion\Run" /v "MemTuner" 2>nul | findstr /I "MemTuner" >nul
if %errorlevel% EQU 0 (
    echo    存在
) else (
    echo    已移除
)
echo.

echo [4] 日志最后 25 行
echo    ---------- MemTuner.log ----------
powershell -NoProfile -Command "if (Test-Path (Join-Path (Split-Path -LiteralPath $env:EXE) 'MemTuner.log')) { Get-Content (Join-Path (Split-Path -LiteralPath $env:EXE) 'MemTuner.log') -Tail 25 } else { '（日志文件不存在）' }"
echo    --------------------------------
echo.

echo [5] 当前内存占用
"%EXE%" --status
echo.
pause
