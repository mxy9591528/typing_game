/*******************************************************************************
 * 文件：game.c
 * 作用：一局游戏的完整流程——选语言 → 选难度 → 输姓名 → 倒计时 → 游戏循环 →
 *       结算评级 → 保存成绩，以及游戏过程中的计分、连击与画面刷新。
 *
 * 模块职责：
 *   本模块是"流程编排层"：它把 ui（画布与键盘）、words（词库）、records（存档）
 *   三个下层模块串联起来，自身不碰控制台句柄，也不碰文件句柄。
 *
 * 状态机（用嵌套循环 + 返回值表示）：
 *   最外层循环 = 语言选择；第二次循环 = 难度选择；
 *   每一层都有"返回上一级"（ESC）与"回到主菜单"两种出口，
 *   靠 select_* 返回 0 表示 ESC、input_player_name 返回 0 表示回到难度选择、
 *   run_countdown/play_round 的返回值区分"取消""词库异常""正常结算"。
 *
 * 计时算法（关键）：
 *   全程只用 ui_now_ms() 的单调毫秒数做差值，不用 time(NULL)，避免系统时间
 *   被调整时倒计时跳变。剩余时间 = 上限 - (现在 - 开局 - 累计暂停时长)，
 *   即"总用时减暂停时长"，暂停多久就等于把结束时刻往后推多久。
 *
 * 计分公式：
 *   单字符得分 = (10 + min(连击/10, 5)) * 难度倍率 / 100；
 *   词条奖励   = 30 * 难度倍率 / 100；
 *   倍率以百分数存于 LevelInfo.score_mul（如 120 表示 ×1.2），
 *   所以最后统一除以 100，避免浮点运算与取整误差。
 *
 * 健壮性：
 *   words 任何一步返回 NULL 都视为词库异常（返回 -1），不会继续解引用；
 *   保存失败只提示、不中断结算，玩家仍能看到本局成绩。
 ******************************************************************************/

#include "game.h"
#include "ui.h"
#include "words.h"
#include "views.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wchar.h>

/* 本次运行中最近使用的玩家姓名，作为下一局的默认值 */
static wchar_t g_last_name[NAME_BUF_SIZE] = L"";

/* 字符显示列宽（与 ui 模块保持一致）。
   0x2E80 是 CJK 部首扩展区的起点：从它开始的汉字、假名、韩文与全角标点
   在控制台里都占两列，之前的 ASCII、拉丁字母与半角符号只占一列。 */
static int cols_of(wchar_t c) {
    return (c >= 0x2E80) ? 2 : 1;
}

/* 姓名中单个字符的显示宽度。
   两个区段取自 Unicode 码表，用十六进制书写便于与码表对照：
     U+4E00 ~ U+9FFF  CJK 统一汉字基本区（常用汉字）
     U+3400 ~ U+4DBF  CJK 扩展 A 区（生僻汉字）
   只承认这两段算 2 列，其余（含全角标点）一律算 1 列，
   比 cols_of 更保守：姓名字段长度校验宁严勿宽，防止输入框被撑破。 */
static int name_char_cols(wchar_t c) {
    if ((c >= 0x4E00 && c <= 0x9FFF) || (c >= 0x3400 && c <= 0x4DBF)) return 2;
    return 1;
}

/* 姓名输入白名单：中英文、数字、下划线、短横线。
   排除空格是硬性要求——空格已被绑定为"暂停"快捷键，
   若允许出现在姓名里，输入姓名时会与游戏内的暂停逻辑产生歧义。 */
static int name_char_allowed(int k) {
    wchar_t c = (wchar_t)k;
    if ((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
        (c >= L'0' && c <= L'9') || c == L'_' || c == L'-') return 1;
    if ((c >= 0x4E00 && c <= 0x9FFF) || (c >= 0x3400 && c <= 0x4DBF)) return 1;  /* 允许汉字 */
    return 0;
}

/* ---------- 第 1 步：语言选择 ---------- */

/* 语言选择菜单：三选一（英文 / 中文 / 混合）。
   返回 1~3 表示选中的语言编号，0 表示玩家按 ESC 取消（回到主菜单）。
   菜单的排版（起始行 8、行距 2）交给 ui_menu 统一处理，
   这里只提供文案，后续加长标签也不会顶到界面外。 */
static int select_language(void) {
    static const wchar_t *labels[3] = {
        L"英文模式  English", L"中文模式  Chinese", L"中英混合  Mixed"
    };
    static const wchar_t *details[3] = {
        L"输入英文单词、数字与符号，适合练习键盘盲打",
        L"输入中文词语、成语与名句，需使用中文输入法",
        L"英文与中文词条随机出现，综合训练中英文输入"
    };
    return ui_menu(L"选择语言模式", L"第 1 / 3 步 · 请选择本局使用的语言模式",
                   labels, details, 3, 8, 2);
}

/* ---------- 第 2 步：难度选择 ---------- */

/* 难度选择菜单：选项数量由 LEVEL_COUNT 决定，增删难度不必改本函数。
   参数 lang 只用于副标题中回显"当前语言"，提示玩家这一步是接在上一步之后的。
   返回 1~LEVEL_COUNT（实际即难度编号），0 表示 ESC 返回语言选择。
   细节：倍率是百分数整数，显示时拆成 "整数部分.十分位" 拼接成 x1.2 的形式，
   避免用浮点格式化带来的 "x1.200000" 之类问题。 */
static int select_level(LangId lang) {
    wchar_t labels[LEVEL_COUNT][64];     /* 标签缓冲放在栈上，长度固定便于 swprintf 限长 */
    wchar_t details[LEVEL_COUNT][160];
    const wchar_t *lp[LEVEL_COUNT], *dp[LEVEL_COUNT];   /* ui_menu 需要指针数组 */
    wchar_t subtitle[128];
    int i;

    for (i = 0; i < LEVEL_COUNT; ++i) {
        const LevelInfo *info = words_level_info(i + 1);   /* 难度编号从 1 开始 */
        swprintf(labels[i], 64, L"%ls %ls", info->name, info->stars);
        swprintf(details[i], 160, L"限时 %d 秒 · 倍率 ×%d.%d · %ls", info->seconds,
                 info->score_mul / 100, (info->score_mul % 100) / 10, info->tagline);
        lp[i] = labels[i];
        dp[i] = details[i];
    }
    swprintf(subtitle, 128, L"第 2 / 3 步 · 当前语言：%ls · 请选择挑战难度",
             words_lang_name(lang));
    return ui_menu(L"选择挑战难度", subtitle, lp, dp, LEVEL_COUNT, 7, 2);
}

/* ---------- 第 3 步：输入玩家姓名 ---------- */

/* 输入玩家姓名（第 3 步）。
   参数 out 输出缓冲；cap 为其容量（元素个数，不是字节数）。
   返回 1 表示输入完成并已写入 out，0 表示玩家按 ESC 要回上一步。
   设计要点：
     1. 预填 g_last_name（上一局用过的名字），连续玩多次不必重复输入；
     2. 校验分三类：字符白名单、缓冲区容量、显示宽度，任一不过就给出具体原因，
        而不是简单丢弃按键让玩家莫名其妙；
     3. 只有 Enter 且内容非空时才落盘到 out 与 g_last_name，
        中途 ESC 不会污染默认值。 */
static int input_player_name(wchar_t *out, size_t cap) {
    wchar_t buf[NAME_BUF_SIZE];
    wchar_t msg[96] = L"";
    int is_first_draw = 1;   /* 首帧不显示错误行，避免刚进来就出现一块空白/提示 */

    if (cap == 0) return 0;  /* 容量为 0 无法写入，直接失败 */
    wcsncpy(buf, g_last_name, NAME_BUF_SIZE - 1);   /* 手动补结束符，防 g_last_name 未终止 */
    buf[NAME_BUF_SIZE - 1] = L'\0';

    for (;;) {
        size_t len = wcslen(buf), i;
        int wcols = 0, cx, k;

        /* 每帧重算显示宽度：删除字符后宽度必须同步回退，不能增量维护 */
        for (i = 0; i < len; ++i) wcols += name_char_cols(buf[i]);

        ui_frame(L"输入玩家姓名", L"第 3 / 3 步 · 准备开始");
        ui_center(3, L"请输入你的姓名，本局成绩将以此姓名保存并参与排行榜", ATTR(COL_CYAN, COL_BLACK));
        ui_box(28, 7, 56, 3, ATTR(COL_CYAN, COL_BLACK), ATTR(COL_WHITE, COL_BLACK), 0);

        /* 用反色空格模拟文本插入符，光标始终跟在已输入内容之后 */
        cx = 30;
        if (len == 0) {
            ui_putc(cx, 8, L' ', ATTR(COL_BLACK, COL_GRAY));
            ui_puts(cx + 2, 8, L"请输入姓名", ATTR(COL_DGRAY, COL_BLACK));
        } else {
            ui_puts(cx, 8, buf, ATTR(COL_WHITE, COL_BLACK));
            ui_putc(cx + wcols, 8, L' ', ATTR(COL_BLACK, COL_GRAY));
        }
        ui_center(11, L"最多 16 列显示宽度（约 8 个汉字或 16 个英文字符）", ATTR(COL_GRAY, COL_BLACK));
        ui_center(12, L"支持中英文、数字、下划线和短横线，不能包含空格或其他符号", ATTR(COL_GRAY, COL_BLACK));
        if (!is_first_draw) {
            /* 行内容为空时画一个空格，保证这一行被"刷掉"旧提示，
               否则上一帧的红色错误文字会残留在屏幕上。 */
            ui_center(14, msg[0] ? msg : L" ", msg[0] ? ATTR(COL_RED, COL_BLACK) : ATTR(COL_GRAY, COL_BLACK));
        }
        ui_center(17, L"Enter 开始游戏    Backspace 删除字符    ESC 返回上一步", ATTR(COL_DGRAY, COL_BLACK));
        ui_flush();
        is_first_draw = 0;

        k = ui_wait_key();
        if (k == KEY_ESC) return 0;
        if (k == KEY_ENTER) {
            if (len == 0) {
                wcscpy(msg, L"姓名不能为空，请输入你的姓名");   /* 空名字不落盘，直接重来 */
                continue;
            }
            /* 用 cap 而非 NAME_BUF_SIZE 作为上限：调用者给的缓冲可能更小 */
            wcsncpy(out, buf, cap - 1);
            out[cap - 1] = L'\0';
            wcsncpy(g_last_name, buf, NAME_BUF_SIZE - 1);
            g_last_name[NAME_BUF_SIZE - 1] = L'\0';
            return 1;
        }
        if (k == KEY_BACKSPACE) {
            if (len > 0) buf[len - 1] = L'\0';   /* len 已是 size_t，>0 判断避免下溢 */
            msg[0] = L'\0';
            continue;
        }
        if (k >= 32 && k != 127) {   /* 过滤控制键与 DEL，只接受可打印字符 */
            wchar_t c = (wchar_t)k;
            if (!name_char_allowed(k)) {
                wcscpy(msg, L"姓名仅支持中英文、数字、下划线和短横线");
            } else if (len + 1 >= NAME_BUF_SIZE) {
                wcscpy(msg, L"姓名长度已达上限");            /* 留 1 个位置给结束符 */
            } else if (wcols + name_char_cols(c) > NAME_MAX_COLS) {
                wcscpy(msg, L"姓名过长：最多 16 列显示宽度");
            } else {
                buf[len] = c;
                buf[len + 1] = L'\0';                        /* 手写结束符，不依赖 wcsncat */
                msg[0] = L'\0';
            }
        }
    }
}

/* ---------- 开始前倒计时 ---------- */

/* 开始前倒计时：3、2、1 各停留约 700ms，再显示约 450ms 的"开始！"。
   参数 name/lang/level 仅用于在画面上回显本局配置，让玩家最后确认一次。
   返回 1 表示进入游戏，0 表示玩家按 ESC 取消本局。
   实现要点：不用 ui_wait_key（会阻塞到有键按下）而用 ui_poll_key 轮询，
   这样才能"既响应按键跳过、又能自己数时间往下走"；
   内层循环每 15ms 睡一次，属于忙等的退化形式——代价是很低的 CPU 占用，
   换来倒计时精度不受 Sleep 粒度影响。
   注意：任意非 ESC 键都会立即开始游戏，这是给熟练玩家的"跳过"通道。 */
static int run_countdown(const wchar_t *name, LangId lang, int level) {
    const LevelInfo *info = words_level_info(level);
    int n;
    unsigned long long t0;

    for (n = 3; n >= 1; --n) {
        t0 = ui_now_ms();
        for (;;) {
            wchar_t big[32], line1[128], line2[128];
            int k;
            ui_frame(L"准备开始", L"按 ESC 取消本局");
            ui_center(5, L"游戏即将开始，请准备好你的双手", ATTR(COL_CYAN, COL_BLACK));
            swprintf(big, 32, L"★   %d   ★", n);
            ui_center(10, big, ATTR(COL_YELLOW, COL_BLACK));
            swprintf(line1, 128, L"玩家：%ls      模式：%ls · %ls",
                     name, words_lang_name(lang), info->name);
            /* 倍率同样按"百分数拆整数位与十分位"显示，与难度选择界面保持一致 */
            swprintf(line2, 128, L"限时：%d 秒      得分倍率：x%d.%d",
                     info->seconds, info->score_mul / 100, (info->score_mul % 100) / 10);
            ui_center(14, line1, ATTR(COL_WHITE, COL_BLACK));
            ui_center(15, line2, ATTR(COL_GRAY, COL_BLACK));
            ui_center(18, L"按 ESC 取消本局，按其他任意键立即开始", ATTR(COL_DGRAY, COL_BLACK));
            ui_flush();

            k = ui_poll_key();
            if (k == KEY_ESC) return 0;
            if (k != KEY_NONE) return 1;          /* 任意键跳过倒计时 */
            if (ui_now_ms() - t0 >= 700) break;    /* 用时间差而非计数判断，卡顿时不会"数快了" */
            ui_sleep_ms(15);
        }
    }

    t0 = ui_now_ms();
    for (;;) {
        int k;
        ui_frame(L"准备开始", L"按 ESC 取消本局");
        ui_center(9, L"开  始  ！", ATTR(COL_GREEN, COL_BLACK));
        ui_center(12, L"加油，挑战正式开始！", ATTR(COL_CYAN, COL_BLACK));
        ui_flush();
        k = ui_poll_key();
        if (k == KEY_ESC) return 0;
        if (ui_now_ms() - t0 >= 450) break;
        ui_sleep_ms(15);
    }
    return 1;
}

/* ---------- 游戏会话与绘制 ---------- */

/* 一局游戏的全部运行状态。
   单独抽成结构体是为了让 draw_game / pause_wait / play_round 共享同一份数据，
   避免十几个局部变量在函数之间传来传去。
   时间相关的字段统一用 unsigned long long 存毫秒时间戳（"截止时刻"而非"剩余时长"），
   这样判断是否闪烁只要比较 now < xxx_until，不需要每帧递减计数。 */
typedef struct {
    wchar_t name[NAME_BUF_SIZE];
    LangId lang;
    int level;
    const LevelInfo *info;   /* 指向 words 模块的静态数据，生命周期覆盖整局 */
    int limit_ms;
    int keystrokes;          /* 击键总数（有效字符输入次数） */
    int correct;             /* 正确数 */
    int errors;              /* 错误数 */
    int combo;               /* 当前连击 */
    int max_combo;           /* 最高连击 */
    int items_done;          /* 已完成词条数 */
    int score;               /* 当前得分 */
    const wchar_t *target;   /* 当前词条 */
    int target_len;
    int pos;                 /* 当前待输入位置 */
    wchar_t wrong_ch;        /* 最近一次错误输入 */
    unsigned long long wrong_until;   /* 错误闪烁截止时刻 */
    wchar_t last_done[48];   /* 最近完成的词条 */
    int last_bonus;
    unsigned long long done_until;    /* 完成提示截止时刻 */
    unsigned long long bs_hint_until; /* 退格提示截止时刻 */
} Session;

/* 取下一个词条并复位进度。
   prev 传给 words_pick，让它尽量避免连续两次抽到同一个词，
   这样连打多个词条时不会出现"刚打完又要打一遍"的突兀感。
   返回 0 表示词库取词失败（NULL 或空串），调用者据此判定词库异常。 */
static int session_next_target(Session *s) {
    const wchar_t *w = words_pick(s->lang, s->level, s->target);
    if (w == NULL || w[0] == L'\0') return 0;
    s->target = w;
    s->target_len = (int)wcslen(w);
    s->pos = 0;
    return 1;
}

/* 单个正确字符的得分：基础 10 分 + 连击奖励，再乘难度倍率
   连击奖励 = 连击数 / 10（整除，即每满 10 连击 +1），上限 5 分，
   所以奖励区间是 0~5；上限存在的意义是防止超长连击让分数失控。
   combo_after 传的是"本次命中后的连击数"，这样第 10 个字符就能吃到第 1 点奖励。
   倍率是百分数整数，先乘后除 100，全程整数运算，结果确定无浮点误差。 */
static int session_char_score(const Session *s, int combo_after) {
    int bonus = combo_after / 10;
    if (bonus > 5) bonus = 5;
    return ((10 + bonus) * s->info->score_mul) / 100;
}

/* 完整输对一个词条的额外奖励：固定 30 分乘难度倍率（同样按百分数处理）。
   与字符分分开计算，是为了让"打完整个词条"有明显的正反馈，
   也让长词条比短词条更划算。 */
static int session_item_bonus(const Session *s) {
    return (30 * s->info->score_mul) / 100;
}

/* 绘制整个游戏界面（不含暂停遮罩）。
   参数 remain_ms 由调用者算好传入，now 是本帧时间戳，用于判断各种提示是否到期。
   布局（画布行号）：
     2~4   面板一：时间进度条、剩余秒数、得分、连击、最高连击、倍率
     5~7   面板二：击键数、正确数、错误数、正确率、速度、已完成词条
     9~18  打字区：目标词条（已输入绿、当前反色块、未输入白）+ 即时反馈行 + 进度行
     20~22 操作提示栏
     24    输入法提示
   所有坐标都是硬编码常量：界面尺寸固定（108 列内框），
   调整布局时只需改这些数字，不涉及任何计算逻辑。 */
static void draw_game(const Session *s, int remain_ms, unsigned long long now) {
    WORD border = ATTR(COL_CYAN, COL_BLACK);
    WORD bg = ATTR(COL_WHITE, COL_BLACK);
    wchar_t right[128], buf[256];
    int i;

    swprintf(right, 128, L"玩家: %ls  │  %ls · %ls",
             s->name, words_lang_name(s->lang), s->info->name);
    ui_frame(L"中英文打字游戏", right);

    /* 面板一：时间进度、得分、连击、倍率 */
    ui_box(2, 2, 108, 3, border, bg, 0);
    ui_puts(4, 3, L"时间", ATTR(COL_GRAY, COL_BLACK));
    ui_puts(9, 3, L"[", ATTR(COL_DGRAY, COL_BLACK));
    ui_puts(30, 3, L"]", ATTR(COL_DGRAY, COL_BLACK));
    {
        int bar_x = 10, bar_w = 20;      /* 进度条固定占 10..29 共 20 列，屏幕宽度有限 */
        int fw = ui_text_width(L"█");    /* 实心块在控制台里的实际列宽：中文代码页下为 2 */
        int ew = ui_text_width(L"░");
        int total, filled = 0, x;
        WORD bar_col = COL_GREEN;
        if (fw < 1) fw = 1;
        if (ew < 1) ew = 1;
        total = bar_w / fw;              /* 铺满 bar_w 列所需的实心块数 */
        if (s->limit_ms > 0) {
            /* 向上取整：remain 哪怕只剩 1ms 也应该点亮 1 格，
               所以分子先加上 (limit-1) 再整除。用 long long 中转防止 remain*total 溢出。 */
            filled = (int)(((long long)remain_ms * total + s->limit_ms - 1) / s->limit_ms);
            if (filled < 0) filled = 0;                 /* 夹紧到 [0,total]，避免画到框外 */
            if (filled > total) filled = total;
        }
        /* 颜色按"剩余比例"分档：≤50% 变红、≤75% 变黄，给玩家渐进式的时间压力 */
        if (remain_ms * 2 <= s->limit_ms) bar_col = COL_RED;
        else if (remain_ms * 4 <= s->limit_ms * 3) bar_col = COL_YELLOW;
        /* 块字符是双列宽的，必须按实际列宽推进、并按列数补足空白部分，
           否则块与块会互相覆盖，或者把进度条撑出右边框 */
        x = bar_x;
        for (i = 0; i < filled; ++i) {
            ui_putc(x, 3, L'█', ATTR(bar_col, COL_BLACK));
            x += fw;
        }
        while (x + ew <= bar_x + bar_w) {
            ui_putc(x, 3, L'░', ATTR(COL_DGRAY, COL_BLACK));
            x += ew;
        }
        swprintf(buf, 256, L"%5.1f 秒", (double)remain_ms / 1000.0);
        ui_puts(32, 3, buf, ATTR(COL_WHITE, COL_BLACK));
    }
    ui_puts(47, 3, L"得分", ATTR(COL_GRAY, COL_BLACK));
    ui_printf(54, 3, ATTR(COL_YELLOW, COL_BLACK), L"%6d", s->score);
    ui_puts(64, 3, L"连击", ATTR(COL_GRAY, COL_BLACK));
    {
        /* 连击数换色：≥10 绿色（已拿满连击奖励），≥5 黄色，其余白色 */
        WORD cattr = (s->combo >= 10) ? ATTR(COL_GREEN, COL_BLACK) :
                     (s->combo >= 5) ? ATTR(COL_YELLOW, COL_BLACK) : ATTR(COL_WHITE, COL_BLACK);
        ui_printf(70, 3, cattr, L"x%-3d", s->combo);   /* %-3d 左对齐，数字位数变化时不抖动 */
    }
    ui_puts(77, 3, L"最高", ATTR(COL_DGRAY, COL_BLACK));
    ui_printf(82, 3, ATTR(COL_GRAY, COL_BLACK), L"x%-3d", s->max_combo);
    ui_puts(90, 3, L"倍率", ATTR(COL_GRAY, COL_BLACK));
    ui_printf(96, 3, ATTR(COL_CYAN, COL_BLACK), L"x%d.%d",
              s->info->score_mul / 100, (s->info->score_mul % 100) / 10);

    /* 面板二：实时成绩（击键数、正确数等） */
    ui_box(2, 5, 108, 3, border, bg, 0);
    ui_puts(4, 6, L"击键数", ATTR(COL_GRAY, COL_BLACK));
    ui_printf(12, 6, ATTR(COL_WHITE, COL_BLACK), L"%5d", s->keystrokes);
    ui_puts(20, 6, L"正确数", ATTR(COL_GRAY, COL_BLACK));
    ui_printf(28, 6, ATTR(COL_GREEN, COL_BLACK), L"%5d", s->correct);
    ui_puts(36, 6, L"错误数", ATTR(COL_GRAY, COL_BLACK));
    ui_printf(44, 6, (s->errors > 0) ? ATTR(COL_RED, COL_BLACK) : ATTR(COL_DGRAY, COL_BLACK),
              L"%5d", s->errors);
    ui_puts(52, 6, L"正确率", ATTR(COL_GRAY, COL_BLACK));
    /* 分母为 0 时显式输出 0.0%，避免 0/0 得到 NaN 后被格式化成 "nan%"，"  */
    swprintf(buf, 256, L"%5.1f%%",
             (s->keystrokes > 0) ? (double)s->correct * 100.0 / (double)s->keystrokes : 0.0);
    ui_puts(60, 6, buf, ATTR(COL_CYAN, COL_BLACK));
    ui_puts(70, 6, L"速度", ATTR(COL_GRAY, COL_BLACK));
    {
        double cpm = 0.0;
        /* 用"已用时间"作分母：已用时间 = 上限 - 剩余。
           乘以 60000 把"每毫秒字符数"换算成"每分钟字符数"。
           elapsed 为 0 时（开局第一帧）跳过除法，防止除零。 */
        long long elapsed = s->limit_ms - remain_ms;
        if (elapsed > 0) cpm = (double)s->correct * 60000.0 / (double)elapsed;
        swprintf(buf, 256, L"%4.0f", cpm);
        ui_puts(76, 6, buf, ATTR(COL_YELLOW, COL_BLACK));
    }
    ui_puts(81, 6, L"字符/分", ATTR(COL_DGRAY, COL_BLACK));
    ui_puts(92, 6, L"词条", ATTR(COL_GRAY, COL_BLACK));
    ui_printf(98, 6, ATTR(COL_WHITE, COL_BLACK), L"%d 个", s->items_done);

    /* 打字区 */
    ui_box(2, 9, 108, 10, border, bg, 0);
    ui_puts(6, 9, L" 打字区 ", ATTR(COL_YELLOW, COL_BLACK));
    ui_center(11, L"请按顺序输入下列内容：输入错误不会前进，直接输入正确字符即可（无需退格）",
              ATTR(COL_GRAY, COL_BLACK));

    {
        /* 词条水平居中：sx 为本行起点，左右各留 "▶ " 与 " ◀" 共 6 列；
           下限夹到 4，防止超长词条把起点推到边框甚至负坐标上。 */
        int tw = ui_text_width(s->target);
        int sx = (UI_W - (tw + 6)) / 2;
        int cx, j;
        if (sx < 4) sx = 4;
        ui_puts(sx, 13, L"▶ ", ATTR(COL_DGRAY, COL_BLACK));
        cx = sx + 3;
        for (j = 0; j < s->target_len; ++j) {
            wchar_t ch = s->target[j];
            WORD a;
            if (j < s->pos) {
                a = ATTR(COL_GREEN, COL_BLACK);                /* 已正确输入 */
            } else if (j == s->pos) {
                /* 当前字符：错误闪烁期间用红底白字，平时用反色块表示光标位置 */
                a = (now < s->wrong_until) ? ATTR(COL_WHITE, COL_RED)   /* 错误闪烁 */
                                           : ATTR(COL_BLACK, COL_GRAY); /* 当前待输入光标块 */
            } else {
                a = ATTR(COL_WHITE, COL_BLACK);                /* 尚未输入 */
            }
            ui_putc(cx, 13, ch, a);
            cx += cols_of(ch);   /* 汉字占 2 列，必须按显示列推进否则后面字符会重叠 */
        }
        ui_puts(cx + 1, 13, L" ◀", ATTR(COL_DGRAY, COL_BLACK));
    }

    /* 即时反馈行
       优先级从上到下：错误提示 > 完成词条 > 退格提示 > 连击鼓励 > 默认提示。
       用"截止时刻"而不是"剩余帧数"控制显示时长，帧率变化不影响提示停留时间。 */
    if (now < s->wrong_until) {
        wchar_t ea[2], wa[2];
        /* 把两个宽字符分别装进长度 1 的字符串，才能用 %ls 打印；
           越界或 pos 异常时退化为 '?'，避免读到目标串之外。 */
        ea[0] = (s->pos >= 0 && s->pos < s->target_len) ? s->target[s->pos] : L'?';
        ea[1] = L'\0';
        wa[0] = s->wrong_ch ? s->wrong_ch : L'?';
        wa[1] = L'\0';
        swprintf(buf, 256, L"× 输入错误：应为「%ls」，你按下了「%ls」，连击已清零", ea, wa);
        ui_center(15, buf, ATTR(COL_RED, COL_BLACK));
    } else if (now < s->done_until) {
        swprintf(buf, 256, L"★ 完成词条「%ls」！奖励 +%d 分", s->last_done, s->last_bonus);
        ui_center(15, buf, ATTR(COL_YELLOW, COL_BLACK));
    } else if (now < s->bs_hint_until) {
        ui_center(15, L"提示：输入错误无需退格，直接输入正确字符即可", ATTR(COL_YELLOW, COL_BLACK));
    } else if (s->combo >= 10) {
        swprintf(buf, 256, L"连续正确 %d 个字符，状态火热！", s->combo);
        ui_center(15, buf, ATTR(COL_GREEN, COL_BLACK));
    } else if (s->combo > 0) {
        swprintf(buf, 256, L"连续正确 %d 个字符，继续保持！", s->combo);
        ui_center(15, buf, ATTR(COL_GRAY, COL_BLACK));
    } else {
        ui_center(15, L"开始输入吧！正确字符会变绿并自动前进", ATTR(COL_GRAY, COL_BLACK));
    }

    /* 进度行：items_done+1 是"当前正在打第几个"，pos/target_len 是本词条进度 */
    swprintf(buf, 256, L"当前第 %d 个词条    本词条进度 %d / %d    已完成 %d 个",
             s->items_done + 1, s->pos, s->target_len, s->items_done);
    ui_center(17, buf, ATTR(COL_GRAY, COL_BLACK));

    /* 操作提示栏 */
    ui_box(2, 20, 108, 3, border, bg, 0);
    ui_puts(4, 21, L"操作", ATTR(COL_CYAN, COL_BLACK));
    ui_puts(10, 21, L"[空格]", ATTR(COL_YELLOW, COL_BLACK));
    ui_puts(17, 21, L"暂停 / 继续", ATTR(COL_GRAY, COL_BLACK));
    ui_puts(31, 21, L"[ESC]", ATTR(COL_YELLOW, COL_BLACK));
    ui_puts(37, 21, L"退出本局", ATTR(COL_GRAY, COL_BLACK));
    ui_puts(49, 21, L"[退格]", ATTR(COL_YELLOW, COL_BLACK));
    ui_puts(56, 21, L"无需使用", ATTR(COL_GRAY, COL_BLACK));
    ui_puts(72, 21, L"连击越高，单字符得分越高", ATTR(COL_DGRAY, COL_BLACK));

    ui_center(24, L"提示：中文模式请使用中文输入法；英文与符号请切换到英文输入状态",
              ATTR(COL_DGRAY, COL_BLACK));
}

/* 暂停遮罩：覆盖在打字区中央
   位置 (26,8)、大小 60x11 是实测能把打字区和进度行完全挡住、
   又不会盖住顶部时间和底部操作栏的折中值；带阴影（ui_box 末参数 1）。
   遮罩里重复显示剩余时间与实时统计，玩家暂停时仍能评估当前表现。 */
static void draw_pause_overlay(const Session *s, int remain_ms) {
    int x = 26, y = 8, w = 60, h = 11;
    WORD b = ATTR(COL_YELLOW, COL_BLACK);
    WORD bg = ATTR(COL_WHITE, COL_BLACK);
    wchar_t buf[160];

    ui_box(x, y, w, h, b, bg, 1);
    ui_puts(x + 4, y, L" 游戏暂停 ", ATTR(COL_YELLOW, COL_BLACK));
    ui_center(y + 2, L"游  戏  已  暂  停", ATTR(COL_YELLOW, COL_BLACK));
    ui_center(y + 4, L"计时已停止，当前进度已保留", ATTR(COL_WHITE, COL_BLACK));
    ui_center(y + 5, L"按 [空格] 继续游戏", ATTR(COL_GREEN, COL_BLACK));
    ui_center(y + 6, L"按 [ESC]  退出本局", ATTR(COL_RED, COL_BLACK));
    swprintf(buf, 160, L"剩余 %.1f 秒 · 击键 %d · 正确 %d · 得分 %d",
             (double)remain_ms / 1000.0, s->keystrokes, s->correct, s->score);
    ui_center(y + 8, buf, ATTR(COL_GRAY, COL_BLACK));
}

/* 暂停等待：空格继续，ESC 退出本局；暂停期间不累计游戏用时
   参数 s/remain_ms 用于绘制遮罩，paused_total 是累计暂停时长的累加器（输出参数）。
   返回 1 继续游戏，0 玩家选择退出本局。
   关键：进入暂停时记下 t0，按空格继续时把 (now - t0) 累加进 paused_total，
   这样主循环里 剩余时间 = 上限 - (现在 - 开局 - 累计暂停) 就自然把暂停时段"抹平"，
   不需要在恢复时去修补 start 或 remain。
   注意这里用 ui_wait_key 阻塞等待：暂停时无需刷新画面，阻塞反而省 CPU。 */
static int pause_wait(const Session *s, int remain_ms, unsigned long long *paused_total) {
    unsigned long long t0 = ui_now_ms();
    for (;;) {
        int k;
        draw_game(s, remain_ms, ui_now_ms());   /* 先画一次底图，再叠遮罩，保证遮罩背后是最新状态 */
        draw_pause_overlay(s, remain_ms);
        ui_flush();
        k = ui_wait_key();
        if (k == KEY_ESC) return 0;            /* 暂停中退出：不计入暂停时长，直接丢弃本局 */
        if (k == L' ') {
            *paused_total += ui_now_ms() - t0;
            return 1;
        }
        /* 其余按键：维持暂停，重新绘制等待 */
    }
}

/* 进行一局游戏：返回 1 正常结束，0 玩家中途退出，-1 词库异常
   参数 name/lang/level 为本局配置，out 用于回传成绩（仅在返回 1 时有效）。
   主循环每帧做三件事：算时间 → 处理本帧所有按键 → 重绘。
   "算时间"在按键处理前后各做一次：处理 256 个按键可能耗时几十毫秒，
   若处理完不重算，画面上的剩余时间就会比实际偏大。 */
static int play_round(const wchar_t *name, LangId lang, int level, Record *out) {
    Session s;
    unsigned long long start, paused_total = 0;
    int finished = 0, aborted = 0, word_error = 0;

    memset(&s, 0, sizeof(s));   /* 清零后各计数与 *_until 初值都是 0，逻辑上即"无提示在显示" */
    wcsncpy(s.name, name, NAME_BUF_SIZE - 1);
    s.lang = lang;
    s.level = level;
    s.info = words_level_info(level);
    if (s.info == NULL) return -1;          /* 难度编号非法：视为词库异常而非玩家退出 */
    s.limit_ms = s.info->seconds * 1000;    /* 秒换算成毫秒，后续计时统一用毫秒 */
    if (!session_next_target(&s)) return -1;

    start = ui_now_ms();
    for (;;) {
        unsigned long long now = ui_now_ms();
        /* 三个量都用 long long：now-start-paused_total 在理论上不会为负，
           但保留有符号类型可以显式判断并夹到 0，防止系统时钟/初值异常导致倒计时变长。 */
        long long elapsed = (long long)(now - start - paused_total);
        long long remain;
        int processed = 0;

        if (elapsed < 0) elapsed = 0;
        remain = (long long)s.limit_ms - elapsed;
        if (remain <= 0) { remain = 0; finished = 1; }   /* 时间耗尽：本帧仍要绘制一次 0 秒 */

        /* 每帧最多处理 256 个按键，防止极端输入量拖慢计时
           这是"背压"设计：即使键盘缓冲区积压大量按键，也不会让一帧卡住数秒，
           剩下的按键留到下一帧处理，画面始终能按时刷新。 */
        while (processed < 256) {
            int k = ui_poll_key();
            if (k == KEY_NONE) break;
            ++processed;

            if (k == KEY_ESC) { aborted = 1; break; }   /* 主动退出：成绩不保存 */
            if (k == L' ') {
                /* 暂停结束后立刻重算时间：暂停期间 now 已推进，必须同步 elapsed/remain，
                   否则恢复的第一帧会误判"时间已到"。 */
                if (!pause_wait(&s, (int)remain, &paused_total)) { aborted = 1; break; }
                now = ui_now_ms();
                elapsed = (long long)(now - start - paused_total);
                if (elapsed < 0) elapsed = 0;
                remain = (long long)s.limit_ms - elapsed;
                if (remain <= 0) { remain = 0; finished = 1; }
                continue;
            }
            if (k == KEY_BACKSPACE) { s.bs_hint_until = now + 1800; continue; }   /* 只提示"无需退格"，不删字符 */
            if (k < 32 || k == 127) continue;    /* 忽略回车、制表等其他控制键 */
            if (finished) continue;              /* 时间已到，忽略残留按键 */

            ++s.keystrokes;                      /* 只有真正参与判定的字符才计入击键数 */
            if ((wchar_t)k == s.target[s.pos]) {
                ++s.correct;
                s.wrong_until = 0;                 /* 正确输入后立即清除此前的错误提示 */
                s.wrong_ch = 0;
                ++s.combo;
                if (s.combo > s.max_combo) s.max_combo = s.combo;
                s.score += session_char_score(&s, s.combo);   /* 传"命中后"的连击数，第 10 个字符即享奖励 */
                ++s.pos;
                if (s.pos >= s.target_len) {
                    /* 词条打完：加奖励分、记录完成信息，然后换下一个词。
                       换词失败说明词库数据异常，标记 word_error 以便返回 -1 区分原因。 */
                    int bonus = session_item_bonus(&s);
                    ++s.items_done;
                    s.score += bonus;
                    s.last_bonus = bonus;
                    wcsncpy(s.last_done, s.target, sizeof(s.last_done) / sizeof(s.last_done[0]) - 1);
                    s.last_done[sizeof(s.last_done) / sizeof(s.last_done[0]) - 1] = L'\0';
                    s.done_until = now + 1600;
                    if (!session_next_target(&s)) { word_error = 1; aborted = 1; break; }
                }
            } else {
                /* 错误处理：不清空 pos（字符不前进）、不扣分，只清连击并记录错误字符，
                   让玩家"直接重按正确键"就能继续，符合盲打练习的习惯。 */
                ++s.errors;
                s.combo = 0;
                s.wrong_ch = (wchar_t)k;
                s.wrong_until = now + 900;
                s.done_until = 0;
            }
        }
        if (aborted) break;

        /* 按键处理完重算时间再绘制，保证画面上的数字与实际剩余一致 */
        now = ui_now_ms();
        elapsed = (long long)(now - start - paused_total);
        if (elapsed < 0) elapsed = 0;
        remain = (long long)s.limit_ms - elapsed;
        if (remain <= 0) { remain = 0; finished = 1; }

        draw_game(&s, (int)remain, now);
        ui_flush();

        if (finished) break;     /* 先画完 0 秒这一帧再退出，避免画面停在旧时间 */
        ui_sleep_ms(12);         /* 约 80fps 的刷新节奏，既流畅又不空转占 CPU */
    }

    if (aborted) return word_error ? -1 : 0;   /* 区分"词库坏了"与"玩家退出"两种中断 */

    /* 正常结束：把会话状态整理成对外可见的 Record。
       先 memset 清零再逐字段赋值，保证 records 模块后续做数据校验时
       不会读到未初始化的垃圾值（例如 elapsed_ms 之外的保留字段）。 */
    memset(out, 0, sizeof(*out));
    wcsncpy(out->name, s.name, NAME_BUF_SIZE - 1);
    out->lang = (int)s.lang;
    out->level = s.level;
    out->score = s.score;
    out->keystrokes = s.keystrokes;
    out->correct = s.correct;
    out->errors = s.errors;
    out->max_combo = s.max_combo;
    out->items_done = s.items_done;
    {
        /* 有效用时 = 现在 - 开局 - 累计暂停，并夹到 [1, 上限]：
           上限保证不会出现"用时超过限时"的荒谬数据（帧间隔可能略超），
           下限 1 毫秒是为了后面计算字符/分时不会除零。 */
        long long final_elapsed = (long long)(ui_now_ms() - start - paused_total);
        if (final_elapsed > s.limit_ms) final_elapsed = s.limit_ms;
        if (final_elapsed < 1) final_elapsed = 1;
        out->elapsed_ms = (int)final_elapsed;
    }
    out->timestamp = (long long)time(NULL);   /* 记录墙上时间，排行榜与历史查询按它排序 */
    return 1;
}

/* ---------- 评级与结算 ---------- */

/* 由得分换算评级字母。阈值从高到低顺序判断，命中即返回，
   所以顺序不能乱（先判 >=2400 再判 >=1600，否则所有高分都会被判成 A）。 */
static wchar_t grade_letter(int score) {
    if (score >= 2400) return L'S';
    if (score >= 1600) return L'A';
    if (score >= 1000) return L'B';
    if (score >= 500) return L'C';
    return L'D';
}

/* 评级对应的文字评价；default 覆盖 D 级与任何非法输入 */
static const wchar_t *grade_title(wchar_t g) {
    switch (g) {
        case L'S': return L"神级表现";
        case L'A': return L"优秀";
        case L'B': return L"良好";
        case L'C': return L"及格";
        default:   return L"继续加油";
    }
}

/* 评级对应的五角星（实心表示达标，空心仅为凑齐 5 颗保持宽度一致） */
static const wchar_t *grade_stars(wchar_t g) {
    switch (g) {
        case L'S': return L"★★★★★";
        case L'A': return L"★★★★☆";
        case L'B': return L"★★★☆☆";
        case L'C': return L"★★☆☆☆";
        default:   return L"★☆☆☆☆";
    }
}

/* 结算页专用的截断绘制：与 views.c 的 fit_put 逻辑相同，但
   1) 缓冲区放大到 400（结算文案里有文件名等较长片段）；
   2) 不判 s == NULL（调用点都是本文件内的字面量或 buf，必不为空）。
   两处刻意不共用函数，是为了让 views.c 的内部辅助保持 static 不外泄。 */
static void fit_put_result(int x, int y, const wchar_t *s, int max_cols, WORD attr) {
    wchar_t buf[400];
    int n = 0, cols = 0, total = 0, limit;
    size_t i;
    for (i = 0; s[i]; ++i) total += cols_of(s[i]);
    limit = (total > max_cols) ? max_cols - 2 : max_cols;   /* 截断时预留 ".." 两列 */
    if (limit < 0) limit = 0;
    for (i = 0; s[i]; ++i) {
        int cw = cols_of(s[i]);
        if (cols + cw > limit) break;   /* 按整字截断 */
        buf[n++] = s[i];
        cols += cw;
    }
    if (total > max_cols && max_cols >= 2) { buf[n++] = L'.'; buf[n++] = L'.'; }
    buf[n] = L'\0';
    ui_puts(x, y, buf, attr);
}

/* 保存成绩、绘制结算页面并等待按键；返回 1 表示查看排行榜
   参数 records 成绩链表，rec 本局成绩，out_node 回传新插入的节点（可为 NULL）。
   关键顺序：
     1. 先 add 再 sort，然后才 rank 查询——名次必须在"本局成绩进入链表并排好序"
        之后计算，否则算出来的是上一局的名次；
     2. 保存失败不改变界面流程，只是把底部提示行换成红色失败原因，
        玩家仍能看到得分与评级（成绩丢在内存里，至少不白打）；
     3. add 返回 NULL 说明 malloc 失败，此时链表没变，名次统一显示"未进入排行榜"。 */
static int show_result(RecordList *records, const Record *rec, RecordNode **out_node) {
    RecordNode *node;
    int rank = 0, total = 0, save_failed = 0, open_board = 0;
    wchar_t save_err[256] = L"";
    wchar_t save_msg[384] = L"";

    if (out_node != NULL) *out_node = NULL;   /* 先置空，失败时调用者拿到的一定是 NULL */
    node = records_add(records, rec);
    records_sort(records, SORT_BY_SCORE);
    total = records->count;
    if (node != NULL) {
        rank = records_rank_of(records, node);
        if (out_node != NULL) *out_node = node;
        if (records_save(records, save_err, 256) != 0) {
            save_failed = 1;
            swprintf(save_msg, 384, L"成绩保存失败：%ls", save_err);
        }
    } else {
        save_failed = 1;
        wcscpy(save_msg, L"内存不足，本局成绩未能加入排行榜");
    }

    for (;;) {   /* 只跑一轮的循环：留出"按键后可重绘"的结构，便于以后加分页 */
        wchar_t g = grade_letter(rec->score);
        wchar_t gbuf[2];
        wchar_t right[128], buf[256], tbuf[64];
        double acc = records_accuracy(rec);   /* 与排行榜口径一致，均由 records 模块计算 */
        double cpm = records_cpm(rec);
        int x, k;

        gbuf[0] = g;                          /* 单字符转成字符串，供 %ls 使用 */
        gbuf[1] = L'\0';
        swprintf(right, 128, L"模式：%ls · %ls",
                 words_lang_name((LangId)rec->lang), words_level_info(rec->level)->name);
        ui_frame(L"本局结算", right);

        ui_box(14, 3, 84, 17, ATTR(COL_CYAN, COL_BLACK), ATTR(COL_WHITE, COL_BLACK), 0);
        ui_puts(18, 3, L" 成绩单 ", ATTR(COL_YELLOW, COL_BLACK));

        ui_puts(18, 5, L"玩家姓名", ATTR(COL_GRAY, COL_BLACK));
        fit_put_result(28, 5, rec->name, 16, ATTR(COL_WHITE, COL_BLACK));   /* 限 16 列，与输入上限呼应 */
        ui_puts(58, 5, L"完成时间", ATTR(COL_GRAY, COL_BLACK));
        records_format_time(rec->timestamp, tbuf, 64, 1);
        ui_puts(68, 5, tbuf, ATTR(COL_WHITE, COL_BLACK));

        ui_puts(18, 6, L"完成词条", ATTR(COL_GRAY, COL_BLACK));
        swprintf(buf, 256, L"%d 个", rec->items_done);
        ui_puts(28, 6, buf, ATTR(COL_WHITE, COL_BLACK));
        ui_puts(58, 6, L"有效用时", ATTR(COL_GRAY, COL_BLACK));
        swprintf(buf, 256, L"%.1f 秒", (double)rec->elapsed_ms / 1000.0);
        ui_puts(68, 6, buf, ATTR(COL_WHITE, COL_BLACK));

        /* 两条手绘横线（16~95 列）分隔"基本信息 / 过程统计 / 最终成绩"三个区块，
           直接逐列画 '─' 比引入表格函数更省事，宽度写死与上面的框一致。 */
        for (x = 16; x <= 95; ++x) ui_putc(x, 7, L'─', ATTR(COL_DGRAY, COL_BLACK));

        ui_puts(18, 8, L"击键总数", ATTR(COL_GRAY, COL_BLACK));
        swprintf(buf, 256, L"%d", rec->keystrokes);
        ui_puts(28, 8, buf, ATTR(COL_WHITE, COL_BLACK));
        ui_puts(42, 8, L"正确数", ATTR(COL_GRAY, COL_BLACK));
        swprintf(buf, 256, L"%d", rec->correct);
        ui_puts(50, 8, buf, ATTR(COL_GREEN, COL_BLACK));
        ui_puts(62, 8, L"错误数", ATTR(COL_GRAY, COL_BLACK));
        swprintf(buf, 256, L"%d", rec->errors);
        ui_puts(70, 8, buf, rec->errors > 0 ? ATTR(COL_RED, COL_BLACK) : ATTR(COL_DGRAY, COL_BLACK));

        ui_puts(18, 9, L"正确率", ATTR(COL_GRAY, COL_BLACK));
        swprintf(buf, 256, L"%.1f%%", acc);
        ui_puts(28, 9, buf, ATTR(COL_CYAN, COL_BLACK));
        ui_puts(42, 9, L"平均速度", ATTR(COL_GRAY, COL_BLACK));
        swprintf(buf, 256, L"%.0f 字符/分", cpm);
        ui_puts(52, 9, buf, ATTR(COL_YELLOW, COL_BLACK));

        ui_puts(18, 10, L"最高连击", ATTR(COL_GRAY, COL_BLACK));
        swprintf(buf, 256, L"x%d", rec->max_combo);
        ui_puts(28, 10, buf, ATTR(COL_GREEN, COL_BLACK));
        ui_puts(42, 10, L"正确/击键", ATTR(COL_GRAY, COL_BLACK));
        swprintf(buf, 256, L"%d / %d", rec->correct, rec->keystrokes);
        ui_puts(54, 10, buf, ATTR(COL_WHITE, COL_BLACK));

        for (x = 16; x <= 95; ++x) ui_putc(x, 11, L'─', ATTR(COL_DGRAY, COL_BLACK));

        ui_puts(18, 13, L"最终得分", ATTR(COL_CYAN, COL_BLACK));
        swprintf(buf, 256, L"%d 分", rec->score);
        ui_puts(28, 13, buf, ATTR(COL_YELLOW, COL_BLACK));
        ui_puts(54, 13, L"综合评级", ATTR(COL_CYAN, COL_BLACK));
        swprintf(buf, 256, L"%ls 级 · %ls", gbuf, grade_title(g));
        ui_puts(64, 13, buf, ATTR(COL_YELLOW, COL_BLACK));
        ui_puts(84, 13, grade_stars(g), ATTR(COL_YELLOW, COL_BLACK));

        ui_puts(18, 15, L"排行榜名次", ATTR(COL_CYAN, COL_BLACK));
        if (rank > 0) {
            /* rank 为 0 表示本局没能进榜（add 失败），与"第 0 名"区分开 */
            swprintf(buf, 256, L"第 %d 名 / 共 %d 条记录", rank, total);
            ui_puts(30, 15, buf, (rank <= 3) ? ATTR(COL_GREEN, COL_BLACK) : ATTR(COL_WHITE, COL_BLACK));
        } else {
            ui_puts(30, 15, L"未进入排行榜", ATTR(COL_RED, COL_BLACK));
        }

        /* 底部状态行：成功用绿色打勾，失败用红色显示具体原因（含系统错误信息） */
        if (!save_failed) {
            swprintf(buf, 256, L"√ 成绩已保存至 data/records.txt（当前共 %d 条记录）", total);
            fit_put_result(18, 16, buf, 78, ATTR(COL_GREEN, COL_BLACK));
        } else {
            fit_put_result(18, 16, save_msg, 78, ATTR(COL_RED, COL_BLACK));
        }

        ui_center(23, L"按 [R] 查看排行榜        按其他键返回主菜单", ATTR(COL_GRAY, COL_BLACK));
        ui_flush();

        k = ui_wait_key();
        if (k == L'r' || k == L'R') open_board = 1;
        break;
    }
    return open_board;
}

/* 中途退出的提示：明确告知"成绩不保存"，避免玩家以为成绩丢了却找不到原因 */
static void show_aborted(void) {
    views_notice(L"已退出本局", L"你已按 ESC 退出本局，本局成绩不会保存",
                 L"返回主菜单后可以重新开始挑战");
}

/* 完整的游戏流程入口
   参数 records 成绩链表，NULL 时直接返回（没有存档容器无法进行游戏）。
   三层循环对应状态机的三次选择，每一层都用 break/return 明确表达"返回上一级"：
     - 语言选择返回 0 → return，回主菜单；
     - 难度选择返回 0 → break，回到语言选择；
     - 输入姓名返回 0 → continue，回到难度选择（此 continue 作用于难度循环）；
     - 倒计时 ESC → return，直接回主菜单（此时已确定要开局，取消即整体取消）；
     - 一局结束（含退出、异常、正常结算）后统一 return，
       因为成绩已记录，再回本菜单重新选语言不符合使用习惯。 */
void game_start(RecordList *records) {
    wchar_t name[NAME_BUF_SIZE] = L"";
    LangId lang;
    int lv;

    if (records == NULL) return;
    for (;;) {                                   /* 语言选择循环 */
        int lg = select_language();
        if (lg == 0) return;
        lang = (LangId)lg;

        for (;;) {                               /* 难度选择循环 */
            lv = select_level(lang);
            if (lv == 0) break;                  /* ESC：返回语言选择 */
            if (!input_player_name(name, NAME_BUF_SIZE)) continue; /* ESC：返回难度选择 */
            if (!run_countdown(name, lang, lv)) return;            /* ESC：取消本局，回主菜单 */

            {
                Record rec;
                RecordNode *node = NULL;
                int res = play_round(name, lang, lv, &rec);
                if (res == 0) { show_aborted(); return; }   /* 玩家中途退出 */
                if (res < 0) {
                    views_notice(L"游戏异常", L"词库数据异常，无法继续本局", L"请重新启动程序后再试");
                    return;
                }
                if (show_result(records, &rec, &node)) {
                    views_leaderboard(records, node);       /* 玩家按 R，带高亮打开排行榜 */
                }
                return;
            }
        }
    }
}
