# 便携版 Makefile：优先使用包内 toolchain/mingw64，找不到时回退到 PATH 中的 gcc
# make          编译
# make run      编译并运行
# make rebuild  清理后重新编译
# make clean    删除可执行文件
#
# 使用包内工具链时请运行 mingw32-make，或先执行 setenv.bat 把 GCC 加入 PATH。
# 日常使用直接双击 build.bat / run.bat 即可，无需 make。

PORTABLE := toolchain/mingw64/bin

ifeq ($(wildcard $(PORTABLE)/gcc.exe),)
CC      := gcc
else
CC      := $(PORTABLE)/gcc.exe
export PATH := $(abspath $(PORTABLE));$(PATH)
endif

CFLAGS  := -std=gnu11 -O2 -Wall -Wextra -Wpedantic -finput-charset=UTF-8 -fexec-charset=GBK -fwide-exec-charset=UTF-16LE -Isrc
SRCS    := src/main.c src/ui.c src/words.c src/records.c src/views.c src/game.c
HDRS    := src/ui.h src/words.h src/records.h src/views.h src/game.h
TARGET  := typing_game.exe

all: $(TARGET)

$(TARGET): $(SRCS) $(HDRS)
	$(CC) $(CFLAGS) $(SRCS) -o $(TARGET)

run: $(TARGET)
	$(TARGET)

rebuild: clean all

# 两种命令各自尝试，失败的由前缀 "-" 忽略：
# MSYS/Git Bash 下用 rm，cmd 下用 del，因此 make clean 在两种环境都能完成清理
clean:
	-@$(RM) $(TARGET)
	-@if exist $(TARGET) del /q $(TARGET) >nul 2>nul

.PHONY: all run rebuild clean
