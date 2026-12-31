/*******************************************************************************
 * 文件：ui.h
 * 作用：控制台界面层的对外接口声明。
 *
 * 说明：
 *   1. 本模块把“画什么”和“怎么显示到控制台”分开。上层（main/game/views）
 *      只向一块逻辑画布写字符，由 ui_flush 负责把变化过的格子增量刷到屏幕，
 *      因此每次重绘不会闪屏，也不需要上层关心光标位置。
 *   2. 逻辑画布按“字符格”计数：一个汉字占 2 格，一个英文/数字占 1 格，
 *      与 Windows 控制台的列宽保持一致，避免中英文混排时边框错位。
 *   3. 画布尺寸不足时，模块会自动放大窗口和缓冲区；退出时恢复原来的
 *      光标、颜色、标题和输入模式，做到“进得去、出得来”。
 ******************************************************************************/

#ifndef TYPING_UI_H
#define TYPING_UI_H

#include <wchar.h>
#include <windows.h>

/* 逻辑画布尺寸（字符格）。UI_W 表示一行可容纳的显示列数，UI_H 表示行数。
   程序启动时会按此尺寸调整控制台窗口，并在实际窗口中居中显示画布。 */
#define UI_W 112
#define UI_H 26

/* 控制台 16 色前景色常量，序号越小颜色越暗（0~7 为暗色，8~15 为亮色） */
enum {
    COL_BLACK = 0, COL_DBLUE = 1, COL_DGREEN = 2, COL_DCYAN = 3,
    COL_DRED = 4, COL_DMAGENTA = 5, COL_BROWN = 6, COL_GRAY = 7,
    COL_DGRAY = 8, COL_BLUE = 9, COL_GREEN = 10, COL_CYAN = 11,
    COL_RED = 12, COL_MAGENTA = 13, COL_YELLOW = 14, COL_WHITE = 15
};

/* 把前景色与背景色打包成一个 WORD 属性值：
   低 4 位（掩码 0x0F）存前景色，共 16 种；第 4~6 位（掩码 0x07 左移 4）存背景色，
   因为控制台背景只有 8 种颜色，高位留空。这正是 SetConsoleTextAttribute 的格式。 */
#define ATTR(fg, bg) ((WORD)(((fg) & 0x0F) | (((bg) & 0x07) << 4)))

/* 统一的键盘事件编码：
   可打印字符直接返回其 Unicode 码点（如 'a'、L'中'），
   特殊键用负数或控制字符表示，便于上层用 switch/if 统一判断。 */
enum {
    KEY_NONE = 0,          /* 当前没有按键 */
    KEY_UP = -1,           /* ↑ */
    KEY_DOWN = -2,         /* ↓ */
    KEY_LEFT = -3,         /* ← */
    KEY_RIGHT = -4,        /* → */
    KEY_ESC = 27,          /* Esc（沿用 ASCII 码） */
    KEY_ENTER = 13,        /* 回车（沿用 ASCII 码） */
    KEY_TAB = 9,           /* Tab（预留） */
    KEY_BACKSPACE = 8      /* 退格（预留） */
};

/* 初始化控制台：保存原状态、调整窗口与缓冲区、设置标题和输入模式。
   成功返回 0；非交互式控制台（例如输出被重定向）返回 -1。 */
int  ui_init(void);

/* 恢复初始化时保存的光标、颜色、标题与输入模式，配合 ui_init 成对使用 */
void ui_shutdown(void);

/* 丢弃“上一帧”的记录，使下一次 ui_flush 全屏重绘。
   用于切换界面时避免残影（例如从游戏页跳到结算页）。 */
void ui_invalidate(void);

/* 用空格和指定属性清空整块逻辑画布 */
void ui_clear(WORD attr);

/* 在 (x, y) 处写入一个字符。x 以显示列计；若写入的是宽字符（汉字），
   会自动占用两列并把右侧一格的旧内容清掉，防止半个汉字残留。 */
void ui_putc(int x, int y, wchar_t ch, WORD attr);

/* 在 (x, y) 处写入一个以 L'\0' 结尾的字符串，自动按字符宽度递进 */
void ui_puts(int x, int y, const wchar_t *s, WORD attr);

/* 带格式的字符串输出，用法与 swprintf 类似，返回写入的字符个数 */
int  ui_printf(int x, int y, WORD attr, const wchar_t *fmt, ...);

/* 在整行范围内水平居中输出字符串（自动按显示宽度计算左侧空格） */
void ui_center(int y, const wchar_t *s, WORD attr);

/* 计算字符串的显示宽度：汉字等全角字符算 2 列，ASCII 算 1 列 */
int  ui_text_width(const wchar_t *s);

/* 画矩形框：(x, y) 为左上角，w/h 为宽高（以列/行计）。
   dbl 非 0 时使用双线边框，否则使用单线；内部用 fill_attr 填充空格。 */
void ui_box(int x, int y, int w, int h, WORD border_attr, WORD fill_attr, int dbl);

/* 清屏并绘制整屏双线外框：title 显示在左上角标题栏，right 显示在右上角 */
void ui_frame(const wchar_t *title, const wchar_t *right);

/* 通用单选菜单：
     title/subtitle   菜单标题与副标题
     labels           各项文字
     details          各项右侧说明，可为 NULL
     count            选项个数
     y_start/row_gap  起始行与行间距
   返回选中的序号（1..count）；按 Esc 返回 0。 */
int  ui_menu(const wchar_t *title, const wchar_t *subtitle,
             const wchar_t *const *labels, const wchar_t *const *details,
             int count, int y_start, int row_gap);

/* 用字符 ch 和属性 attr 填充一个矩形区域（用于高亮条、分隔区） */
void ui_fill(int x, int y, int w, int h, wchar_t ch, WORD attr);

/* 把逻辑画布与上一帧比较，仅输出有变化的字符，降低闪烁与开销 */
void ui_flush(void);

/* 非阻塞取键：有按键立即返回其编码，无按键返回 KEY_NONE。
   游戏主循环靠它实现“一边倒计时一边接收输入”。 */
int  ui_poll_key(void);

/* 阻塞取键：没有按键时等待，期间仍会响应窗口尺寸变化并重绘 */
int  ui_wait_key(void);

/* 取单调递增的毫秒计时（用于计算用时与倒计时） */
unsigned long long ui_now_ms(void);

/* 休眠指定毫秒，用于简单的动画节奏控制 */
void ui_sleep_ms(int ms);

#endif /* TYPING_UI_H */
