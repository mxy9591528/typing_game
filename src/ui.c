/*******************************************************************************
 * 文件：ui.c
 * 作用：控制台界面层的实现——逻辑画布、增量刷新、键盘输入与状态恢复。
 *
 * 核心思想：双缓冲画布
 *   g_ch/g_attr 是"当前帧"，p_ch/p_attr 是"上一帧"。
 *   上层所有绘制都只写当前帧；ui_flush 逐格比较两帧，
 *   只把发生变化的区域输出到控制台。好处是：
 *     1. 不会整屏闪烁（只有变化处重画）；
 *     2. 上层可以反复重绘同一界面而不必担心性能；
 *     3. 光标位置由本模块统一管理，上层无需关心行列换算。
 *
 * 关于宽字符：
 *   Windows 控制台中一个汉字占两列，而 wchar_t 数组里它只占一个元素。
 *   为了按"显示列"定位，画布中宽字符占两格：首格存字符本身，
 *   尾格存 TAIL 标记。写入新内容时若覆盖到宽字符的任一半，
 *   会同时清掉另一半，避免屏幕上出现"半个汉字"。
 ******************************************************************************/

#include "ui.h"

#include <conio.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* 宽字符在画布中占两格：首格存字符，次格存此占位标记。
   0xFFFF 不是合法的 BMP 字符，控制台里不可能真正出现，
   因此可以安全地用它表示"这一格属于左边那个汉字的右半边"。 */
#define TAIL 0xFFFFu

/* 双缓冲画布：[行][列]，g_ 为当前帧，p_ 为上一帧（用于比较差异） */
static wchar_t g_ch[UI_H][UI_W];
static WORD    g_attr[UI_H][UI_W];
static wchar_t p_ch[UI_H][UI_W];
static WORD    p_attr[UI_H][UI_W];

/* 控制台句柄与运行状态 */
static HANDLE g_out = INVALID_HANDLE_VALUE;   /* 标准输出（屏幕） */
static HANDLE g_in = INVALID_HANDLE_VALUE;    /* 标准输入（键盘） */
static int    g_inited = 0;                   /* 是否已完成初始化 */
static int    g_force = 0;                    /* 置 1 表示下次刷新需要全屏重绘 */
static int    g_prev_valid = 0;               /* 上一帧是否有效（首次刷新时无效） */

/* 初始化时保存的原控制台状态，退出时原样恢复 */
static DWORD g_orig_out_mode = 0;
static DWORD g_orig_in_mode = 0;
static WORD  g_orig_attr = ATTR(COL_GRAY, COL_BLACK);
static CONSOLE_CURSOR_INFO g_orig_cursor = { 25, TRUE };
static wchar_t g_orig_title[256];
static int g_ctrl_installed = 0;              /* 是否已注册 Ctrl+C 处理函数 */

/* 上一次刷新的"可见区域"位置与大小，用于判断窗口是否被移动/缩放 */
static int g_last_vx = -1, g_last_vy = -1, g_last_vw = -1, g_last_vh = -1;
/* 窗口过小提示的显示状态，避免每帧重复绘制同一条提示 */
static int g_warn_shown = 0;
static int g_last_warn_w = -1, g_last_warn_h = -1;

/* 需要向控制台实测宽度的“东亚宽度不确定（Ambiguous）”字符：
   间隔号、乘号、破折号、弯引号、箭头、平方根、比较号、实心/浅色块、三角、星号。
   这类字符在中文代码页(936)+点阵字体的经典控制台里实际占 2 列，
   而在 TrueType 字体的终端里可能只占 1 列；界面里却把它们当 1 列来排版，
   于是该行后面的内容整体右移，导致右侧边框错位、断线，画布贴满窗口时还会
   折行覆盖下一行。因此初始化时逐字符实测，避免写死任何假设。
   注意：制表符类（─│┌┐═║ 等）实测恒为 1 列，不参与实测，保持原有排版。 */
static const wchar_t g_amb_chars[] =
    L"\x00B7\x00D7\x2014\x201C\x201D\x2190\x2191\x2192\x2193"
    L"\x221A\x2264\x2265\x2588\x2591\x25B6\x25C0\x2605\x2606";
#define AMB_COUNT ((int)(sizeof(g_amb_chars) / sizeof(g_amb_chars[0]) - 1))
static int g_amb_width[AMB_COUNT];   /* 与 g_amb_chars 一一对应的实测宽度 */
static int g_amb_valid = 0;          /* 是否已完成实测 */

/* 计算字符在控制台中的显示宽度：中日韩文字及全角符号占 2 格。
   这里按 Unicode 区段判断，覆盖常见汉字、假名、韩文、全角标点与扩展汉字；
   控制字符（如 '\t'、'\n'）返回 0，表示不占位、不应写入画布。 */
static int wc_width(wchar_t c) {
    unsigned int u = (unsigned int)c;
    if (u == 0 || u < 32 || (u >= 0x7F && u < 0xA0)) return 0;          /* 控制字符、DEL、C1 控制符：不占位 */
    if ((u >= 0x1100 && u <= 0x115F) ||                                 /* 韩文字母（组合用） */
        (u >= 0x2E80 && u <= 0xA4CF && u != 0x303F) ||                  /* CJK 部首、假名、汉字、注音等 */
        (u >= 0xAC00 && u <= 0xD7A3) ||                                 /* 韩文音节 */
        (u >= 0xF900 && u <= 0xFAFF) ||                                 /* CJK 兼容汉字 */
        (u >= 0xFE30 && u <= 0xFE4F) ||                                 /* CJK 兼容形式（竖排标点） */
        (u >= 0xFF00 && u <= 0xFF60) ||                                 /* 全角 ASCII（含全角标点） */
        (u >= 0xFFE0 && u <= 0xFFE6) ||                                 /* 全角符号（￥、￠ 等） */
        (u >= 0x20000 && u <= 0x3FFFD))                                 /* CJK 扩展 B 及以后（增补平面） */
        return 2;
    /* 其余字符默认 1 列，但上表中的符号宽度随字体/代码页变化，
       必须采用初始化时对控制台实测的结果，否则整行会横向错位。 */
    if (g_amb_valid) {
        int i;
        for (i = 0; i < AMB_COUNT; ++i)
            if (g_amb_chars[i] == c) return g_amb_width[i];
    }
    return 1;
}

/* 计算整个字符串的显示宽度（用于居中、右对齐与截断判断）。
   注意：宽度不等于 wcslen 的结果，中文串的宽度是字符数的两倍。 */
int ui_text_width(const wchar_t *s) {
    int w = 0;
    if (s == NULL) return 0;
    for (; *s; ++s) w += wc_width(*s);
    return w;
}

/* 写入单个字符格，同时维护宽字符首尾两格的完整性。
   三种情况：
     1. 目标格是某个宽字符的尾格 → 把首格改成空格（整个汉字作废）；
     2. 目标格本身是宽字符的首格 → 把尾格改成空格（避免留下半个字符）；
     3. 普通字符格 → 直接覆盖。
   这是保证中英文混排时边框不错位的关键函数。 */
static void canvas_cell(int x, int y, wchar_t ch, WORD attr) {
    if (x < 0 || x >= UI_W || y < 0 || y >= UI_H) return;
    if (g_ch[y][x] == TAIL) {                 /* 覆盖了宽字符的尾格 */
        if (x - 1 >= 0) g_ch[y][x - 1] = L' ';
        g_ch[y][x] = L' ';
    } else if (wc_width(g_ch[y][x]) == 2) {   /* 覆盖了宽字符的首格 */
        if (x + 1 < UI_W && g_ch[y][x + 1] == TAIL) g_ch[y][x + 1] = L' ';
    }
    g_ch[y][x] = ch;
    g_attr[y][x] = attr;
}

/* 在 (x, y) 写入一个字符（x 以显示列计）。
   宽字符需要连续两格：首格存字符、次格存 TAIL；
   若宽字符正好落在画布最后一列，无法容纳尾格，则改写成空格，
   宁可少显示一个汉字，也不让画布结构被破坏。 */
void ui_putc(int x, int y, wchar_t ch, WORD attr) {
    int w;
    if (y < 0 || y >= UI_H || x < 0 || x >= UI_W || ch == 0) return;
    w = wc_width(ch);
    if (w == 0) return;
    if (w == 2) {
        if (x + 1 >= UI_W) { canvas_cell(x, y, L' ', attr); return; }
        canvas_cell(x, y, ch, attr);
        if (g_ch[y][x + 1] != TAIL) {
            if (wc_width(g_ch[y][x + 1]) == 2 && x + 2 < UI_W && g_ch[y][x + 2] == TAIL)
                g_ch[y][x + 2] = L' ';
            g_ch[y][x + 1] = TAIL;
        }
        g_attr[y][x + 1] = attr;
        return;
    }
    canvas_cell(x, y, ch, attr);
}

/* 在 (x, y) 写入字符串，按每个字符的实际显示宽度向右推进。
   越过画布右边界的部分自动截断（而不是报错），
   这样上层即使算错宽度也不会造成数组越界。 */
void ui_puts(int x, int y, const wchar_t *s, WORD attr) {
    int cx = x;
    if (s == NULL || y < 0 || y >= UI_H) return;
    if (cx < 0) cx = 0;
    for (; *s; ++s) {
        int w = wc_width(*s);
        if (w == 0) continue;
        if (cx >= UI_W || cx + w > UI_W) break;  /* 超出画布自动截断，防止越界 */
        ui_putc(cx, y, *s, attr);
        cx += w;
    }
}

/* 格式化输出：先在局部缓冲区拼好字符串，再交给 ui_puts 按宽度绘制。
   若格式化失败或超长，则保证缓冲区以 '\0' 结尾，只显示能容纳的部分。
   返回值为写入的显示宽度（不是字符个数）。 */
int ui_printf(int x, int y, WORD attr, const wchar_t *fmt, ...) {
    wchar_t buf[512];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vswprintf(buf, sizeof(buf) / sizeof(buf[0]), fmt, ap);
    va_end(ap);
    if (n < 0) { buf[0] = L'\0'; return 0; }
    buf[sizeof(buf) / sizeof(buf[0]) - 1] = L'\0';
    ui_puts(x, y, buf, attr);
    return ui_text_width(buf);
}

/* 水平居中输出：左侧留白 = (画布宽度 - 文字显示宽度) / 2。
   文字比画布还宽时贴左边显示（x 取 0），不会出现负坐标。 */
void ui_center(int y, const wchar_t *s, WORD attr) {
    int x;
    if (s == NULL) return;
    x = (UI_W - ui_text_width(s)) / 2;
    if (x < 0) x = 0;
    ui_puts(x, y, s, attr);
}

/* 清空整块画布：全部填成空格并统一颜色。
   只改内存中的当前帧，真正输出到屏幕由随后的 ui_flush 完成。 */
void ui_clear(WORD attr) {
    int x, y;
    for (y = 0; y < UI_H; ++y)
        for (x = 0; x < UI_W; ++x) {
            g_ch[y][x] = L' ';
            g_attr[y][x] = attr;
        }
}

/* 用字符 ch 填充矩形区域。逐格调用 ui_putc，
   因此填充宽字符时同样能正确维护 TAIL 标记。 */
void ui_fill(int x, int y, int w, int h, wchar_t ch, WORD attr) {
    int i, j;
    for (j = y; j < y + h; ++j)
        for (i = x; i < x + w; ++i)
            ui_putc(i, j, ch, attr);
}

/* 画矩形框：(x, y) 左上角，w/h 宽高（含边框本身）。
   绘制顺序为"先填内部，再描四条边"，这样填充色不会盖住边框。
   所有坐标都会裁剪到画布范围内，框不完全在画布内时只画可见部分。
   dbl 为真时用双线制表符（╔╗╚╝═║），否则用单线（┌┐└┘─│）。 */
void ui_box(int x, int y, int w, int h, WORD border_attr, WORD fill_attr, int dbl) {
    int i, x2, y2;
    wchar_t c_tl, c_tr, c_bl, c_br, c_h, c_v;
    if (w < 2 || h < 2) return;
    x2 = x + w - 1;
    y2 = y + h - 1;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x2 >= UI_W) x2 = UI_W - 1;
    if (y2 >= UI_H) y2 = UI_H - 1;
    if (x2 < x || y2 < y) return;

    if (dbl) { c_tl = L'╔'; c_tr = L'╗'; c_bl = L'╚'; c_br = L'╝'; c_h = L'═'; c_v = L'║'; }
    else     { c_tl = L'┌'; c_tr = L'┐'; c_bl = L'└'; c_br = L'┘'; c_h = L'─'; c_v = L'│'; }

    /* 先用空格填充内部，再描绘边框 */
    for (i = y + 1; i < y2; ++i)
        ui_fill(x + 1, i, x2 - x - 1, 1, L' ', fill_attr);
    for (i = x + 1; i < x2; ++i) {
        ui_putc(i, y, c_h, border_attr);
        ui_putc(i, y2, c_h, border_attr);
    }
    for (i = y + 1; i < y2; ++i) {
        ui_putc(x, i, c_v, border_attr);
        ui_putc(x2, i, c_v, border_attr);
    }
    ui_putc(x, y, c_tl, border_attr);
    ui_putc(x2, y, c_tr, border_attr);
    ui_putc(x, y2, c_bl, border_attr);
    ui_putc(x2, y2, c_br, border_attr);
}

/* 清屏并绘制全屏双线外框，标题嵌入上边框，右侧信息右对齐。
   每画一个新页面都先调用它，相当于"重置画布 + 画统一的外框"，
   使所有界面保持一致的视觉风格。 */
void ui_frame(const wchar_t *title, const wchar_t *right) {
    WORD bg = ATTR(COL_WHITE, COL_BLACK);
    ui_clear(bg);
    ui_box(0, 0, UI_W, UI_H, ATTR(COL_CYAN, COL_BLACK), bg, 1);
    if (title != NULL && title[0] != L'\0') {
        wchar_t buf[128];
        swprintf(buf, 128, L" %ls ", title);
        ui_puts(3, 0, buf, ATTR(COL_YELLOW, COL_BLACK));
    }
    if (right != NULL && right[0] != L'\0') {
        wchar_t buf[160];
        int w, x;
        swprintf(buf, 160, L" %ls ", right);
        w = ui_text_width(buf);
        x = UI_W - 3 - w;
        if (x < 0) x = 0;
        ui_puts(x, 0, buf, ATTR(COL_CYAN, COL_BLACK));
    }
}

/* 通用单选菜单：支持方向键 + Enter、数字快捷键，ESC 返回 0。
   每次循环重画整屏再等待按键，因此选中项移动时旧高亮会被自然清除。
   返回值为 1 起的序号，正好与界面上的 [1] [2] ... 对应。 */
int ui_menu(const wchar_t *title, const wchar_t *subtitle,
            const wchar_t *const *labels, const wchar_t *const *details,
            int count, int y_start, int row_gap) {
    int sel = 0, i;
    if (count <= 0 || labels == NULL) return 0;
    if (count > 9) count = 9;
    if (row_gap < 1) row_gap = 1;

    for (;;) {
        ui_frame(title, L"");
        if (subtitle != NULL) ui_center(3, subtitle, ATTR(COL_CYAN, COL_BLACK));
        for (i = 0; i < count; ++i) {
            int y = y_start + i * row_gap;
            int selected = (i == sel);
            WORD bg = selected ? ATTR(COL_WHITE, COL_DBLUE) : ATTR(COL_WHITE, COL_BLACK);
            WORD key_attr = selected ? ATTR(COL_YELLOW, COL_DBLUE) : ATTR(COL_YELLOW, COL_BLACK);
            WORD det_attr = selected ? ATTR(COL_WHITE, COL_DBLUE) : ATTR(COL_GRAY, COL_BLACK);
            if (selected) ui_fill(6, y, 100, 1, L' ', ATTR(COL_WHITE, COL_DBLUE));
            ui_printf(8, y, key_attr, L"[%d]", i + 1);
            ui_puts(14, y, labels[i] ? labels[i] : L"", bg);
            if (details != NULL && details[i] != NULL)
                ui_puts(42, y, details[i], det_attr);
        }
        ui_center(UI_H - 4, L"↑ / ↓ 选择    Enter 确认    数字键直接选择    ESC 返回",
                  ATTR(COL_GRAY, COL_BLACK));
        ui_flush();

        {
            int k = ui_wait_key();
            /* 上下键循环移动：加 count-1 再取模，等价于"减一"，且避免负数 */
            if (k == KEY_UP) sel = (sel + count - 1) % count;
            else if (k == KEY_DOWN) sel = (sel + 1) % count;
            else if (k == KEY_ENTER) return sel + 1;
            else if (k == KEY_ESC) return 0;
            else if (k >= L'1' && k <= L'0' + count) return k - L'0';  /* 数字键直选 */
        }
    }
}

/* ---------- 控制台状态保存与恢复 ---------- */

/* 恢复控制台原貌：颜色、光标、标题、输出/输入模式。
   用 g_inited 作为"只恢复一次"的开关，
   因为正常退出（ui_shutdown）、atexit 与 Ctrl+C 三条路径都可能调用它。 */
static void restore_console(void) {
    if (!g_inited) return;
    g_inited = 0;   /* 置位防止重复恢复 */
    if (g_out != INVALID_HANDLE_VALUE) {
        SetConsoleTextAttribute(g_out, g_orig_attr);
        SetConsoleCursorInfo(g_out, &g_orig_cursor);
        if (g_orig_title[0]) SetConsoleTitleW(g_orig_title);
        SetConsoleMode(g_out, g_orig_out_mode);
    }
    if (g_in != INVALID_HANDLE_VALUE) SetConsoleMode(g_in, g_orig_in_mode);
}

/* 对外接口：恢复控制台状态。可重复调用，内部有防重入保护。 */
void ui_shutdown(void) {
    restore_console();
}

/* Ctrl+C / 关闭窗口等信号：恢复控制台后干净退出。
   没有这个处理，用户按 Ctrl+C 后控制台会停留在隐藏光标、
   改了输入模式的状态，后续操作会异常。 */
static BOOL WINAPI ctrl_handler(DWORD type) {
    (void)type;
    restore_console();
    ExitProcess(1);
    return TRUE;
}

/* 窗口小于画布时，尝试自动扩大缓冲区与窗口（不同终端不一定成功，失败则显示提示）。
   分两步：先扩大缓冲区（只能增大不能缩小），再调整可见窗口矩形。
   每次调整后重新读取实际尺寸，因为系统可能不接受超大的请求。 */
static void try_enlarge(CONSOLE_SCREEN_BUFFER_INFO *ci) {
    int vw = ci->srWindow.Right - ci->srWindow.Left + 1;
    int vh = ci->srWindow.Bottom - ci->srWindow.Top + 1;
    COORD want;
    SMALL_RECT r;
    if (vw >= UI_W && vh >= UI_H) return;

    want.X = (SHORT)(ci->dwSize.X < UI_W ? UI_W : ci->dwSize.X);
    want.Y = (SHORT)(ci->dwSize.Y < UI_H ? UI_H : ci->dwSize.Y);
    if (want.X != ci->dwSize.X || want.Y != ci->dwSize.Y)
        SetConsoleScreenBufferSize(g_out, want);
    if (!GetConsoleScreenBufferInfo(g_out, ci)) return;
    vw = ci->srWindow.Right - ci->srWindow.Left + 1;
    vh = ci->srWindow.Bottom - ci->srWindow.Top + 1;
    if (vw >= UI_W && vh >= UI_H) return;

    r = ci->srWindow;
    if (vw < UI_W) r.Right = (SHORT)(r.Left + UI_W - 1);
    if (vh < UI_H) r.Bottom = (SHORT)(r.Top + UI_H - 1);
    SetConsoleWindowInfo(g_out, TRUE, &r);
}

/* 实测 g_amb_chars 中每个字符在控制台里占几列：
   做法是“写入一个字符后读光标坐标，看前进几列”。
   探测点取可见区最后一行的首列，ui_init 之后紧接着的首帧全屏重绘会把
   这些试探字符连同整块可见区域一起擦掉，不会在界面上留下痕迹。
   任何一步失败都保留默认宽度 1，保证低版本/受限终端也能正常工作。 */
static void probe_ambiguous_widths(void) {
    CONSOLE_SCREEN_BUFFER_INFO ci, now;
    COORD save, at;
    int i;

    g_amb_valid = 1;
    for (i = 0; i < AMB_COUNT; ++i) g_amb_width[i] = 1;
    if (!GetConsoleScreenBufferInfo(g_out, &ci)) return;
    save = ci.dwCursorPosition;
    at.Y = ci.srWindow.Bottom;
    at.X = ci.srWindow.Left;
    for (i = 0; i < AMB_COUNT; ++i) {
        DWORD written = 0;
        int w;
        if (!SetConsoleCursorPosition(g_out, at)) break;
        if (!WriteConsoleW(g_out, &g_amb_chars[i], 1, &written, NULL)) break;
        if (!GetConsoleScreenBufferInfo(g_out, &now)) break;
        w = (int)now.dwCursorPosition.X - (int)at.X;
        g_amb_width[i] = (w == 2) ? 2 : 1;   /* 只区分 1 列与 2 列 */
    }
    SetConsoleCursorPosition(g_out, save);
}

/* 初始化控制台。
   依次完成：
     1. 取得输入/输出句柄并确认确实是控制台（否则返回 -1，由 main 报错退出）；
     2. 保存原始输入模式、输出模式、颜色、光标、标题，供退出时恢复；
     3. 隐藏光标（界面自己绘制光标块），关闭"快速编辑"，避免误点鼠标造成输入冻结；
     4. 注册退出清理：atexit 兜底 + Ctrl+C 处理函数；
     5. 尝试放大窗口到画布尺寸；
     6. 实测“东亚宽度不确定”符号的真实列宽，并重置刷新状态。
   返回 0 表示成功。 */
int ui_init(void) {
    CONSOLE_SCREEN_BUFFER_INFO ci;
    CONSOLE_CURSOR_INFO cci;
    DWORD in_mode;

    if (g_inited) return 0;
    g_in = GetStdHandle(STD_INPUT_HANDLE);
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (g_in == INVALID_HANDLE_VALUE || g_out == INVALID_HANDLE_VALUE) return -1;
    if (!GetConsoleMode(g_in, &g_orig_in_mode)) return -1;
    if (!GetConsoleMode(g_out, &g_orig_out_mode)) return -1;
    if (!GetConsoleScreenBufferInfo(g_out, &ci)) return -1;

    g_orig_title[0] = L'\0';
    GetConsoleTitleW(g_orig_title, (DWORD)(sizeof(g_orig_title) / sizeof(g_orig_title[0]) - 1));
    g_orig_attr = ci.wAttributes;
    if (!GetConsoleCursorInfo(g_out, &g_orig_cursor)) {
        g_orig_cursor.dwSize = 25;
        g_orig_cursor.bVisible = TRUE;
    }
    g_inited = 1;

    /* 隐藏光标（界面自绘光标块），关闭“快速编辑”避免鼠标点击冻结输入 */
    cci.dwSize = 25;
    cci.bVisible = FALSE;
    SetConsoleCursorInfo(g_out, &cci);
    in_mode = (g_orig_in_mode & ~(DWORD)ENABLE_QUICK_EDIT_MODE) | ENABLE_EXTENDED_FLAGS;
    SetConsoleMode(g_in, in_mode);
    SetConsoleTitleW(L"中英文打字游戏 - C语言课程设计");

    atexit(ui_shutdown);
    if (!g_ctrl_installed) {
        SetConsoleCtrlHandler(ctrl_handler, TRUE);
        g_ctrl_installed = 1;
    }
    try_enlarge(&ci);
    probe_ambiguous_widths();   /* 先量出符号的真实列宽，后续排版才与屏幕一致 */

    g_force = 1;
    g_prev_valid = 0;
    g_last_vx = g_last_vy = g_last_vw = g_last_vh = -1;
    g_warn_shown = 0;
    g_last_warn_w = g_last_warn_h = -1;
    ui_clear(ATTR(COL_GRAY, COL_BLACK));
    return 0;
}

/* 输出某一行中的一段画布内容，自动按颜色分段写入。
   控制台的 SetConsoleTextAttribute 是"状态式"的，一次只能用一个属性，
   因此这里把连续同色的字符合并成一段，每段设置一次颜色后整体写出，
   减少 API 调用次数，也避免每个字符都切换颜色造成闪烁。
   sx/sy 是这段内容在屏幕上的起始坐标（已含居中偏移），
   行首若落在宽字符尾格上会向右跳过，防止从半个汉字开始输出。 */
static void write_span(int row, int start, int end, int sx, int sy) {
    wchar_t buf[UI_W + 2];
    int col;
    if (start < 0) start = 0;
    if (end > UI_W) end = UI_W;
    while (start < end && g_ch[row][start] == TAIL) { ++start; ++sx; }
    if (start >= end) return;

    SetConsoleCursorPosition(g_out, (COORD){ (SHORT)sx, (SHORT)sy });
    col = start;
    while (col < end) {
        WORD a = g_attr[row][col];
        int n = 0, c = col;
        DWORD written = 0;
        while (c < end && g_attr[row][c] == a) {
            wchar_t ch = g_ch[row][c];
            if (ch != TAIL && n < UI_W) buf[n++] = ch;
            ++c;
        }
        if (n > 0) {
            SetConsoleTextAttribute(g_out, a);
            WriteConsoleW(g_out, buf, (DWORD)n, &written, NULL);
        }
        col = c;
    }
}

/* 清空可见区域的一行：填充空格并把颜色重置为默认灰白，
   用于全屏重绘前把上一次的残留内容擦掉。 */
static void clear_screen_row(int vx, int vy_row, int vw) {
    COORD home = { (SHORT)vx, (SHORT)vy_row };
    DWORD written = 0;
    FillConsoleOutputCharacterW(g_out, L' ', (DWORD)vw, home, &written);
    FillConsoleOutputAttribute(g_out, ATTR(COL_GRAY, COL_BLACK), (DWORD)vw, home, &written);
}

/* 窗口过小时给出友好提示，窗口恢复后自动继续。
   提示只显示三行文字，并记录"上次提示时的窗口尺寸"：
   尺寸没变化就不重复绘制，避免每一帧都重画造成闪烁；
   尺寸一旦变化就重画一次，让用户看到"当前尺寸/所需尺寸"的实时变化。 */
static void show_size_warning(int vx, int vy, int vw, int vh) {
    wchar_t lines[3][128];
    WORD attrs[3];
    int i;
    if (g_warn_shown && vw == g_last_warn_w && vh == g_last_warn_h) return;
    g_last_warn_w = vw;
    g_last_warn_h = vh;
    g_warn_shown = 1;
    g_prev_valid = 0;

    SetConsoleTextAttribute(g_out, ATTR(COL_GRAY, COL_BLACK));
    for (i = 0; i < vh; ++i) clear_screen_row(vx, vy + i, vw > 0 ? vw : 1);

    swprintf(lines[0], 128, L"窗口过小，无法完整显示游戏界面");
    swprintf(lines[1], 128, L"当前窗口：%d × %d    至少需要：%d × %d", vw, vh, UI_W, UI_H);
    swprintf(lines[2], 128, L"请最大化窗口或拖动边缘放大，程序会自动恢复显示");
    attrs[0] = ATTR(COL_YELLOW, COL_BLACK);
    attrs[1] = ATTR(COL_WHITE, COL_BLACK);
    attrs[2] = ATTR(COL_GRAY, COL_BLACK);
    for (i = 0; i < 3; ++i) {
        int w = ui_text_width(lines[i]);
        int x = (vw - w) / 2;
        int y = vh / 2 - 1 + i;
        DWORD written = 0;
        if (x < 0) x = 0;
        if (y < 0) continue;
        if (y >= vh) continue;
        SetConsoleTextAttribute(g_out, attrs[i]);
        SetConsoleCursorPosition(g_out, (COORD){ (SHORT)(vx + x), (SHORT)(vy + y) });
        WriteConsoleW(g_out, lines[i], (DWORD)wcslen(lines[i]), &written, NULL);
    }
    SetConsoleTextAttribute(g_out, ATTR(COL_GRAY, COL_BLACK));
}

/* 标记下一帧必须全屏重绘。切换页面或窗口尺寸变化后调用，
   避免新界面与旧界面的差异被"增量比较"漏掉。 */
void ui_invalidate(void) {
    g_force = 1;
}

/* 把当前帧刷新到屏幕——本模块的核心函数。
   处理流程：
     1. 读取可见区域位置与大小；
     2. 窗口比画布小：显示"窗口过小"提示并直接返回（不输出残缺界面）；
     3. 计算画布在窗口中的居中偏移；
     4. 判断是否需要全屏重绘：首次刷新、被强制重绘、窗口位置/尺寸变化；
     5. 全屏重绘：先擦掉可见区域，再逐行输出整块画布；
        增量刷新：逐行比较当前帧与上一帧，只输出"有变化"的连续区段；
        比较时若遇到宽字符则一次跳两格，避免从半个汉字开始输出；
     6. 保存当前帧作为下一轮的"上一帧"，并记录本次窗口状态。

   这样既保证了正确性（不会漏画），又兼顾了性能与观感（不会闪屏）。 */
void ui_flush(void) {
    CONSOLE_SCREEN_BUFFER_INFO ci;
    int vx, vy, vw, vh, offx, offy, full, x, y;

    if (!g_inited) return;
    if (!GetConsoleScreenBufferInfo(g_out, &ci)) return;
    vx = ci.srWindow.Left;
    vy = ci.srWindow.Top;
    vw = ci.srWindow.Right - ci.srWindow.Left + 1;
    vh = ci.srWindow.Bottom - ci.srWindow.Top + 1;
    if (vw < UI_W || vh < UI_H) {
        show_size_warning(vx, vy, vw, vh);
        return;
    }
    g_warn_shown = 0;
    g_last_warn_w = g_last_warn_h = -1;

    offx = (vw - UI_W) / 2;
    offy = (vh - UI_H) / 2;
    full = (!g_prev_valid || g_force ||
            vx != g_last_vx || vy != g_last_vy || vw != g_last_vw || vh != g_last_vh);

    if (full) {
        for (y = 0; y < vh; ++y) clear_screen_row(vx, vy + y, vw);
        for (y = 0; y < UI_H; ++y)
            write_span(y, 0, UI_W, vx + offx, vy + offy + y);
    } else {
        for (y = 0; y < UI_H; ++y) {
            x = 0;
            while (x < UI_W) {
                int st;
                if (g_ch[y][x] == p_ch[y][x] && g_attr[y][x] == p_attr[y][x]) {
                    ++x;
                    continue;
                }
                st = x;
                while (x < UI_W) {
                    if (g_ch[y][x] == p_ch[y][x] && g_attr[y][x] == p_attr[y][x]) break;
                    if (g_ch[y][x] != TAIL && wc_width(g_ch[y][x]) == 2) x += 2;
                    else ++x;
                }
                if (x > UI_W) x = UI_W;
                write_span(y, st, x, vx + offx + st, vy + offy + y);
            }
        }
    }

    memcpy(p_ch, g_ch, sizeof(g_ch));
    memcpy(p_attr, g_attr, sizeof(g_attr));
    g_prev_valid = 1;
    g_force = 0;
    g_last_vx = vx;
    g_last_vy = vy;
    g_last_vw = vw;
    g_last_vh = vh;
}

/* ---------- 键盘与时间 ---------- */

/* 阻塞方式读取一个按键。
   使用 _getwch（宽字符版）而不是 getch，中文输入法提交的字符才能正确读到。
   方向键等扩展键会先返回 0 或 0xE0，再跟一个扫描码，这里把两者合并成统一的键值；
   其他未使用的功能键返回 KEY_NONE，由上层忽略。 */
static int ui_read_key_blocking(void) {
    wchar_t c = _getwch();
    if (c == 0 || c == 0xE0) {
        wchar_t sc = _getwch();
        switch (sc) {
            /* 0x48/0x50/0x4B/0x4D 是键盘 BIOS 扫描码（不是 ASCII 字符码），
               分别对应方向键的上、下、左、右，属于固定不变的硬件编码。 */
            case 0x48: return KEY_UP;
            case 0x50: return KEY_DOWN;
            case 0x4B: return KEY_LEFT;
            case 0x4D: return KEY_RIGHT;
            default:   return KEY_NONE;   /* 其他功能键直接忽略 */
        }
    }
    /* 0xD800~0xDBFF 是 UTF-16 高位代理，说明该字符在增补平面（占 4 字节），
       _getwch 一次只能取半个，这里再取一次把低位丢弃，避免残留在缓冲区里 */
    if (c >= 0xD800 && c <= 0xDBFF) {
        (void)_getwch();
        return KEY_NONE;
    }
    if (c == 0) return KEY_NONE;
    return (int)c;
}

/* 非阻塞取键：_kbhit 先判断缓冲区里有没有按键，
   有才调用阻塞读取，因此不会卡住调用者。游戏主循环靠它做到"边倒计时边响应输入"。 */
int ui_poll_key(void) {
    if (!g_inited) return KEY_NONE;
    if (!_kbhit()) return KEY_NONE;
    return ui_read_key_blocking();
}

/* 阻塞取键：循环"探测—短暂休眠—刷新"，
   使得在等待用户按键期间，窗口缩放也能被及时感知并重绘，
   而不是像普通 getch 那样把界面卡住直到按键到来。 */
int ui_wait_key(void) {
    for (;;) {
        int k = ui_poll_key();
        if (k != KEY_NONE) return k;
        ui_sleep_ms(20);
        ui_flush();   /* 等待期间持续响应窗口缩放 */
    }
}

/* 取单调递增的毫秒数（GetTickCount64 从系统启动开始计时）。
   与 time() 不同，它不受系统时间被修改的影响，适合计算用时与倒计时。 */
unsigned long long ui_now_ms(void) {
    return (unsigned long long)GetTickCount64();
}

/* 休眠指定毫秒。对非正数直接忽略，避免传入负值时被转换成巨大的无符号数。 */
void ui_sleep_ms(int ms) {
    if (ms > 0) Sleep((DWORD)ms);
}
