@echo off
chcp 65001 >nul
rem ===========================================================================
rem  MemTuner 构建脚本
rem  依赖：MinGW-w64 (g++)。也可用 MSYS2 / TDM-GCC / WinLibs 等任意 64 位 g++。
rem  产物：MemTuner.exe（静态链接，单文件，零运行库依赖）
rem ===========================================================================
setlocal

set "SRC=%~dp0src\MemTuner.cpp"
set "OUT=%~dp0MemTuner.exe"
set "RES=%TEMP%\MemTuner-%RANDOM%-%RANDOM%.o"

rem ---- 自动寻找 g++ ----
set GXX=
for %%G in (g++.exe) do set "GXX=%%~$PATH:G"
if "%GXX%"=="" if exist "D:\msys64\mingw64\bin\g++.exe" set GXX=D:\msys64\mingw64\bin\g++.exe
if "%GXX%"=="" if exist "C:\msys64\mingw64\bin\g++.exe" set GXX=C:\msys64\mingw64\bin\g++.exe
if "%GXX%"=="" (
  echo [错误] 未找到 g++，请安装 MinGW-w64 并将其 bin 目录加入 PATH。
  pause
  exit /b 1
)

for %%G in ("%GXX%") do set "BIN=%%~dpG"
set "PATH=%BIN%;%PATH%"
echo 使用编译器: "%GXX%"
"%BIN%windres.exe" -J rc -O coff -c 65001 -DRC_INVOKED -i "%SRC%" -o "%RES%"
if errorlevel 1 (
  echo [失败] 无法生成版本资源，请检查 MinGW-w64 的 windres。
  exit /b 1
)
echo 正在编译...

"%GXX%" -std=c++17 -Wall -Wextra -O2 -s -municode -mwindows -static -static-libgcc -static-libstdc++ ^
  -finput-charset=UTF-8 -fexec-charset=UTF-8 ^
  -o "%OUT%" "%SRC%" "%RES%" ^
  -lpsapi -lshell32 -luser32 -lgdi32 -ladvapi32
set "BUILD_RC=%ERRORLEVEL%"
del /q "%RES%"
if not "%BUILD_RC%"=="0" (
  echo.
  echo [失败] 编译出错。
  pause
  exit /b 1
)

echo.
echo [成功] 已生成: "%OUT%"
for %%A in ("%OUT%") do echo         文件大小: %%~zA 字节
echo.
echo 常用命令：
echo   MemTuner.exe --install    设置开机自动启动
echo   MemTuner.exe --status     查看当前内存状态
echo   MemTuner.exe --once       立即执行一次检测与优化
echo   MemTuner.exe --stop       停止后台实例
echo.
pause
