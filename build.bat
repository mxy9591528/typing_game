@echo off
rem 编译“中英文打字游戏”
rem 工具链查找顺序：
rem   1) 本目录下的便携 GCC：toolchain\mingw64
rem   2) 环境变量 GCC_HOME 指向的 bin 目录
rem   3) 系统 PATH 中的 gcc
setlocal
cd /d "%~dp0"

set "PORTABLE=%~dp0toolchain\mingw64\bin"
if exist "%PORTABLE%\gcc.exe" (
    set "PATH=%PORTABLE%;%PATH%"
    echo [工具链] 使用包内便携 GCC：toolchain\mingw64
) else if defined GCC_HOME (
    set "PATH=%GCC_HOME%;%PATH%"
    echo [工具链] 使用环境变量 GCC_HOME 指定的 GCC：%GCC_HOME%
) else (
    echo [工具链] 未发现包内工具链，尝试使用系统 PATH 中的 gcc
)

where gcc >nul 2>nul
if errorlevel 1 (
    echo [错误] 找不到 gcc。请确认以下任一条件：
    echo        1. 本目录存在完整的 toolchain\mingw64；
    echo        2. 已设置 GCC_HOME 指向 gcc.exe 所在目录；
    echo        3. 已安装 MinGW-w64 并将其 bin 目录加入 PATH。
    exit /b 1
)

set "CFLAGS=-std=gnu11 -O2 -Wall -Wextra -Wpedantic -finput-charset=UTF-8 -fexec-charset=GBK -fwide-exec-charset=UTF-16LE -Isrc"
gcc %CFLAGS% src\main.c src\ui.c src\words.c src\records.c src\views.c src\game.c -o typing_game.exe
if errorlevel 1 (
    echo [失败] 编译未通过，请查看上方错误信息。
    exit /b 1
)

echo [成功] 已生成 typing_game.exe
exit /b 0
