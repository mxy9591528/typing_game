/*******************************************************************************
 * 文件：views.c
 * 作用：各功能界面的绘制与按键处理——确认框、提示框、排行榜、历史记录查询、
 *       词库预览、游戏帮助、清空记录。
 *
 * 模块职责：
 *   本模块只做"把界面画出来 + 处理本界面的按键"，不自己读写文件、不自己挑词，
 *   成绩数据通过 records 链表指针传入，词条通过 words 模块的查询接口获取。
 *   这样界面层与数据层解耦，改界面不会影响存档格式。
 *
 * 关键设计：
 *   1. 表格用"列宽数组 + 表线函数"统一描述：每列宽度固定，单元格按显示宽度居中，
 *      因为汉字占 2 列而 wchar_t 只占 1 个元素，用显示列计算才能让中英文混排对齐；
 *   2. 排行榜只显示前 10 名：链表本身已按得分降序排好，顺序扫一遍取前 10 个即可，
 *      无需再排序，也无需额外数组，省内存也省时间；
 *   3. 历史查询排序的是"指针数组"而不是记录本体，避免打乱链表原有顺序
 *      （排行榜依赖该顺序，若原地排序会把排行榜的顺序破坏掉）；
 *   4. 所有用户可见文本都经 fit_put 按列宽截断并以 ".." 收尾，
 *      防止超长姓名/词条把表格边框顶穿；
 *   5. 清空记录采用"先让空表成功落盘，再清内存"的顺序，保证磁盘与内存状态一致。
 *
 * 坐标约定：本模块的坐标都是画布坐标（左上角为 0,0），由 ui 模块统一换算成
 * 真实控制台位置；绘制只写缓冲，最后调用 ui_flush 一次性输出。
 ******************************************************************************/

#include "views.h"
#include "ui.h"
#include "words.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* ---------- 通用绘制辅助 ---------- */

/* 计算单个字符占用的显示列数。
   0x2E80 起是 CJK 部首扩展/假名/韩文/汉字/全角标点的起点，
   这些字符在控制台里占两列，其余（ASCII 等）占一列。
   与 ui 模块使用同一判据，否则本模块算出的列宽会和实际绘制错位。 */
static int ch_cols(wchar_t c) {
    return (c >= 0x2E80) ? 2 : 1;   /* 与 ui 模块保持一致：中日韩字符占 2 列 */
}

/* 将字符串按显示宽度限制绘制，超长时截断并以 ".." 结尾
   参数：x,y    起始画布坐标
         s      待绘制字符串（NULL 直接返回，避免调用者到处判空）
         max_cols 允许占用的最大显示列数
         attr   颜色属性
   实现分两趟：第一趟只累加总宽度，用来判断"到底要不要截断"；
   第二趟才真正拷贝，因为只有确定要截断时才需要在末尾腾出 2 列放 ".."。
   注意 buf 留了 3 个元素的余量（2 个点 + 1 个结束符），防止写越界。 */
static void fit_put(int x, int y, const wchar_t *s, int max_cols, WORD attr) {
    wchar_t buf[160];
    int n = 0, cols = 0, total = 0;
    size_t i;
    int limit;
    if (s == NULL) return;
    for (i = 0; s[i]; ++i) total += ch_cols(s[i]);   /* 第一趟：求总显示宽度 */
    limit = (total > max_cols) ? max_cols - 2 : max_cols;   /* 要截断就预留 2 列给 ".." */
    if (limit < 0) limit = 0;                        /* 单元格窄到放不下 ".." 时退化为全截断 */
    for (i = 0; s[i]; ++i) {
        int cw = ch_cols(s[i]);
        if (cols + cw > limit) break;                /* 按整字截断，绝不半个汉字 */
        if (n < (int)(sizeof(buf) / sizeof(buf[0])) - 3) buf[n++] = s[i];  /* 再兜一层缓冲区上限 */
        cols += cw;
    }
    if (total > max_cols && max_cols >= 2) {         /* 只有确实截断了才补省略号 */
        buf[n++] = L'.';
        buf[n++] = L'.';
    }
    buf[n] = L'\0';
    ui_puts(x, y, buf, attr);
}

/* 在宽度为 w 的单元格内居中绘制
   放得下就按 (w - tw) / 2 计算左边距（整除天然向下取整，偏左一点视觉上更稳）；
   放不下则交给 fit_put 截断，保证内容永不越出单元格。 */
static void cell_center(int x, int y, int w, const wchar_t *s, WORD attr) {
    int tw;
    if (s == NULL) return;
    tw = ui_text_width(s);
    if (tw > w) {
        fit_put(x, y, s, w, attr);
    } else {
        int px = x + (w - tw) / 2;
        ui_puts(px, y, s, attr);
    }
}

/* 绘制表格横向边框：kind 0=上边框 1=分隔线 2=下边框
   三组制表符分别对应三种 kind，避免调用处写一堆 if。
   cx 从 x 开始逐列推进：先画左端字符，再画 w[i] 个 '─'，
   列与列之间插入中缝字符（最后一列之后不插），最后补右端字符。
   因此整条线的宽度正好是 n+1+sum(w)，与调用者的 totalw 计算方式一致。 */
static void table_line(int x, int y, const int *w, int n, int kind, WORD attr) {
    wchar_t left = (kind == 0) ? L'┌' : (kind == 1 ? L'├' : L'└');
    wchar_t mid = (kind == 0) ? L'┬' : (kind == 1 ? L'┼' : L'┴');
    wchar_t right = (kind == 0) ? L'┐' : (kind == 1 ? L'┤' : L'┘');
    int cx = x, i, j;
    ui_putc(cx++, y, left, attr);
    for (i = 0; i < n; ++i) {
        for (j = 0; j < w[i]; ++j) ui_putc(cx++, y, L'─', attr);
        if (i < n - 1) ui_putc(cx++, y, mid, attr);   /* 最后一列后面不画中缝 */
    }
    ui_putc(cx, y, right, attr);
}

/* 判断 name 是否"包含"关键字 kw（用于历史记录的模糊查询）。
   返回 1 表示匹配，0 表示不匹配。
   空关键字视为匹配全部，这是"留空查询所有记录"的实现方式。
   kl > nl 时直接返回 0，省去无意义的扫描。
   大小写折叠只处理 ASCII 的 A~Z：中文没有大小写概念，
   自己算而不是调 towlower 是为了不依赖 locale 设置，行为在任何环境下都一致。 */
static int name_contains(const wchar_t *name, const wchar_t *kw) {
    size_t nl = wcslen(name), kl = wcslen(kw), i, j;
    if (kl == 0) return 1;
    if (kl > nl) return 0;
    for (i = 0; i + kl <= nl; ++i) {          /* 逐起点尝试，i+kl<=nl 保证子串不越界 */
        for (j = 0; j < kl; ++j) {
            wchar_t a = name[i + j], b = kw[j];
            if (a >= L'A' && a <= L'Z') a = (wchar_t)(a - L'A' + L'a');
            if (b >= L'A' && b <= L'Z') b = (wchar_t)(b - L'A' + L'a');
            if (a != b) break;
        }
        if (j == kl) return 1;                /* 内层完整走完说明整段匹配 */
    }
    return 0;
}

/* 姓名关键字输入的白名单校验：只允许中英文、数字、下划线与短横线。
   采用"白名单"而非"黑名单"，是为了从源头上排除空格（空格在游戏里是暂停键）
   和各种控制字符，避免它们进入存档文件后破坏 "|" 分隔的字段格式。
   汉字按常用基本区(0x4E00~0x9FFF)与扩展 A 区(0x3400~0x4DBF)两段放行。 */
static int input_char_allowed(int k) {
    wchar_t c = (wchar_t)k;
    if ((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
        (c >= L'0' && c <= L'9') || c == L'_' || c == L'-') return 1;
    if ((c >= 0x4E00 && c <= 0x9FFF) || (c >= 0x3400 && c <= 0x4DBF)) return 1; /* 常用汉字 */
    return 0;
}

/* ---------- 确认框与提示框 ---------- */

/* 是/否确认框。参数 title/question 允许为 NULL，此时使用默认文案。
   死循环直到按到有效键：只有 Y 返回 1，N 或 ESC 返回 0，
   其余按键一律忽略（而不是当作取消），避免误触导致误删数据。 */
int views_confirm(const wchar_t *title, const wchar_t *question) {
    for (;;) {
        int k;
        ui_frame(title != NULL ? title : L"请确认", L"");
        ui_center(10, question != NULL ? question : L"确定要继续吗？", ATTR(COL_YELLOW, COL_BLACK));
        ui_center(13, L"[Y] 确定        [N] / [ESC] 取消", ATTR(COL_GRAY, COL_BLACK));
        ui_flush();
        k = ui_wait_key();
        if (k == L'y' || k == L'Y') return 1;
        if (k == L'n' || k == L'N' || k == KEY_ESC) return 0;
    }
}

/* 单页提示框：line1 为主信息（黄色），line2 为补充说明（灰色），可为 NULL。
   内部调用 ui_wait_key 等待"任意键"，用 (void) 显式丢弃返回值，
   表示这里确实不关心按了哪个键。 */
void views_notice(const wchar_t *title, const wchar_t *line1, const wchar_t *line2) {
    ui_frame(title != NULL ? title : L"提示", L"");
    if (line1 != NULL && line1[0]) ui_center(10, line1, ATTR(COL_YELLOW, COL_BLACK));
    if (line2 != NULL && line2[0]) ui_center(12, line2, ATTR(COL_GRAY, COL_BLACK));
    ui_center(15, L"按任意键继续", ATTR(COL_CYAN, COL_BLACK));
    ui_flush();
    (void)ui_wait_key();
}

/* ---------- 排行榜 ---------- */

/* 排行榜：按得分降序显示前 10 名，支持按难度筛选。
   参数 records   成绩链表（已按得分降序排好，本函数不再排序）
        highlight 需要高亮的节点，通常是玩家刚打完的这一局；可为 NULL
   绘制区域：第 2 行为筛选标签，第 4~6 行为表头，第 7 行起最多 10 行数据，
              第 19 行为统计摘要，第 21 行高亮说明，第 23 行按键说明。
   按键约定：0~4 切换筛选难度（0 表示全部），ESC 或 Enter 返回。
   返回值：无（用 ESC/Enter 结束本界面）。 */
void views_leaderboard(const RecordList *records, const RecordNode *highlight) {
    static const int cw[8] = { 6, 16, 16, 8, 8, 10, 6, 18 };   /* 8 列各自的显示列宽 */
    const int ncol = 8;
    int totalw = ncol + 1, tx, filter = 0, i;   /* totalw 初值为竖线数 ncol+1 */
    if (records == NULL) return;
    for (i = 0; i < ncol; ++i) totalw += cw[i];
    tx = (UI_W - totalw) / 2;                   /* 整张表水平居中 */

    for (;;) {                                  /* 每次按键后整屏重绘，靠 ui 的差分刷新避免闪烁 */
        const RecordNode *p;
        const RecordNode *shown[10];            /* 固定 10 个槽位，只缓存要显示的前 10 名 */
        int shown_n = 0, match_total = 0;
        wchar_t summary[160];

        /* 一趟遍历同时完成"统计合格条数"与"取前 10 名"：链表已排序，
           所以先遇到的必然名次靠前，凑满 10 个后只继续计数不再存指针。 */
        for (p = records->head; p != NULL; p = p->next) {
            if (filter == 0 || p->data.level == filter) {
                ++match_total;
                if (shown_n < 10) shown[shown_n++] = p;
            }
        }

        ui_frame(L"排行榜", L"按得分降序排列");

        /* 难度筛选标签
           先算 5 个标签的总宽度（含间距）再居中，选中项用"反色 + 左右各补一个空格"
           的方式做出类似按钮的视觉效果；额外 +10 是给左侧 "筛选难度  " 留的位置。 */
        {
            static const wchar_t *tabs[5] = { L"[0]全部", L"[1]入门", L"[2]进阶", L"[3]高手", L"[4]大师" };
            int w[5], total = 10, x, t;
            for (t = 0; t < 5; ++t) { w[t] = ui_text_width(tabs[t]); total += w[t] + (t < 4 ? 2 : 0); }
            x = (UI_W - total) / 2;
            ui_puts(x, 2, L"筛选难度  ", ATTR(COL_GRAY, COL_BLACK));
            x += 10;
            for (t = 0; t < 5; ++t) {
                if (t == filter) ui_puts(x - 1, 2, L" ", ATTR(COL_BLACK, COL_GRAY));
                ui_puts(x, 2, tabs[t], (t == filter) ? ATTR(COL_BLACK, COL_GRAY)
                                                      : ATTR(COL_DGRAY, COL_BLACK));
                if (t == filter) ui_puts(x + w[t], 2, L" ", ATTR(COL_BLACK, COL_GRAY));
                x += w[t] + (t < 4 ? 2 : 0);
            }
        }

        if (shown_n == 0) {
            /* 空列表要区分两种情况：一条记录都没有（首次使用），
               还是只是当前筛选难度下没有记录（换个筛选即可看到）。 */
            if (records->count == 0) {
                ui_center(10, L"暂无成绩记录", ATTR(COL_YELLOW, COL_BLACK));
                ui_center(12, L"完成一局游戏后，成绩会自动出现在这里", ATTR(COL_GRAY, COL_BLACK));
            } else {
                wchar_t msg[96];
                swprintf(msg, 96, L"「%ls」难度暂无成绩记录", words_level_info(filter)->name);
                ui_center(10, msg, ATTR(COL_YELLOW, COL_BLACK));
                ui_center(12, L"按 0 查看全部难度，或选择其他难度", ATTR(COL_GRAY, COL_BLACK));
            }
        } else {
            static const wchar_t *heads[8] = {
                L"名次", L"玩家", L"模式·难度", L"得分", L"正确率", L"速度/分", L"连击", L"完成时间"
            };
            int cx, row;
            WORD bar_attr = ATTR(COL_CYAN, COL_BLACK);

            /* 表头：上边框 → 表头文字 → 分隔线，三层结构固定不变 */
            table_line(tx, 4, cw, ncol, 0, bar_attr);
            cx = tx + 1;                          /* +1 跳过左端竖线 */
            for (i = 0; i < ncol; ++i) {
                cell_center(cx, 5, cw[i], heads[i], ATTR(COL_CYAN, COL_BLACK));
                cx += cw[i] + 1;                  /* 每列之后有 1 列竖线 */
            }
            table_line(tx, 6, cw, ncol, 1, bar_attr);

            for (row = 0; row < shown_n; ++row) {
                const Record *r = &shown[row]->data;
                int y = 7 + row;
                int hl = (highlight != NULL && shown[row] == highlight);   /* 比较节点指针即可判定高亮 */
                WORD base = hl ? ATTR(COL_WHITE, COL_DBLUE) : ATTR(COL_WHITE, COL_BLACK);
                WORD sep = hl ? ATTR(COL_WHITE, COL_DBLUE) : ATTR(COL_CYAN, COL_BLACK);
                WORD sub = hl ? ATTR(COL_WHITE, COL_DBLUE) : ATTR(COL_DGRAY, COL_BLACK);
                wchar_t buf[64], mode[48], tbuf[32];

                if (hl) ui_fill(tx, y, totalw, 1, L' ', base);   /* 先把整行铺成高亮底色 */

                cx = tx;
                ui_putc(cx++, y, L'│', sep);

                /* 名次列：高亮优先，其余前三名分别用金/青/品红，突出前三甲 */
                swprintf(buf, 64, L"%d", row + 1);
                {
                    WORD ra;
                    if (hl) ra = ATTR(COL_YELLOW, COL_DBLUE);
                    else if (row == 0) ra = ATTR(COL_YELLOW, COL_BLACK);
                    else if (row == 1) ra = ATTR(COL_CYAN, COL_BLACK);
                    else if (row == 2) ra = ATTR(COL_MAGENTA, COL_BLACK);
                    else ra = ATTR(COL_WHITE, COL_BLACK);
                    cell_center(cx, y, cw[0], buf, ra);
                }
                cx += cw[0]; ui_putc(cx++, y, L'│', sep);

                /* 玩家列：高亮行末尾要留出 1 列给 ★，所以截断宽度比其他行再多减 1 */
                fit_put(cx + 1, y, r->name, cw[1] - (hl ? 3 : 2), base);
                if (hl) ui_puts(cx + cw[1] - 2, y, L"★", ATTR(COL_YELLOW, COL_DBLUE));
                cx += cw[1]; ui_putc(cx++, y, L'│', sep);

                /* 模式·难度列：难度名查不到时显示 "?"，防止 words 返回 NULL 导致崩溃；
                   大师难度额外用品红标出，一眼就能看出高分来自最高难度。 */
                swprintf(mode, 48, L"%ls·%ls", words_lang_name((LangId)r->lang),
                         words_level_info(r->level) ? words_level_info(r->level)->name : L"?");
                cell_center(cx, y, cw[2], mode,
                            (r->level == 4 && !hl) ? ATTR(COL_MAGENTA, COL_BLACK) : base);
                cx += cw[2]; ui_putc(cx++, y, L'│', sep);

                swprintf(buf, 64, L"%d", r->score);
                cell_center(cx, y, cw[3], buf, hl ? ATTR(COL_YELLOW, COL_DBLUE) : ATTR(COL_YELLOW, COL_BLACK));
                cx += cw[3]; ui_putc(cx++, y, L'│', sep);

                /* 正确率与速度都交给 records 模块统一计算，避免各界面算法不一致 */
                swprintf(buf, 64, L"%.1f%%", records_accuracy(r));
                cell_center(cx, y, cw[4], buf, base);
                cx += cw[4]; ui_putc(cx++, y, L'│', sep);

                swprintf(buf, 64, L"%.0f", records_cpm(r));
                cell_center(cx, y, cw[5], buf, base);
                cx += cw[5]; ui_putc(cx++, y, L'│', sep);

                swprintf(buf, 64, L"x%d", r->max_combo);
                cell_center(cx, y, cw[6], buf, sub);
                cx += cw[6]; ui_putc(cx++, y, L'│', sep);

                /* 时间统一格式化为 "YYYY-MM-DD HH:MM"，便于同屏比较先后 */
                records_format_time(r->timestamp, tbuf, 32, 0);
                cell_center(cx, y, cw[7], tbuf, sub);
                cx += cw[7]; ui_putc(cx, y, L'│', sep);   /* 最后一列后补右端竖线 */
            }
            table_line(tx, 7 + shown_n, cw, ncol, 2, bar_attr);   /* 下边框紧跟最后一行 */
        }

        /* 摘要行同时给出"库中总条数"与"当前筛选下的条数"，
           让玩家明白为什么列表只有这么几行（被筛选或只显示前 10 名）。 */
        swprintf(summary, 160, L"共 %d 条记录 · 当前筛选：%ls · 显示前 %d 名",
                 records->count, filter == 0 ? L"全部" : words_level_info(filter)->name, shown_n);
        ui_center(19, summary, ATTR(COL_GRAY, COL_BLACK));
        if (highlight != NULL) ui_center(21, L"★ 高亮行是你刚刚完成的成绩", ATTR(COL_YELLOW, COL_BLACK));
        ui_center(23, L"按 0~4 切换筛选难度    ESC / Enter 返回", ATTR(COL_DGRAY, COL_BLACK));
        ui_flush();

        {
            int k = ui_wait_key();
            if (k == KEY_ESC || k == KEY_ENTER) return;
            if (k == L'0') filter = 0;               /* 0 表示不限难度 */
            else if (k >= L'1' && k <= L'4') filter = k - L'0';   /* 字符编码相减即得数字 */
            /* 其他按键不改变状态，下一轮仍按原筛选重绘 */
        }
    }
}

/* ---------- 历史记录查询 ---------- */

/* 时间倒序比较器：越新的记录排在越前面，返回值语义与 qsort 一致
   （负数表示 a 应排在 b 之前）。时间戳相同时用得分降序作为次级关键字，
   保证同一秒内保存的多条记录顺序稳定，不会每次查询都变来变去。 */
static int cmp_time_desc(const Record *a, const Record *b) {
    if (a->timestamp != b->timestamp) return a->timestamp > b->timestamp ? -1 : 1;
    if (a->score != b->score) return a->score > b->score ? -1 : 1;
    return 0;
}

/* 历史记录查询：先输入姓名关键字（可留空），再按时间倒序显示匹配结果。
   参数 records 成绩链表（只读，本函数不修改任何记录）
   绘制区域：输入阶段在第 3~15 行；结果阶段在第 2 行为汇总、
              第 4~6 行表头、第 7 行起最多 10 行数据，第 23 行为按键说明。
   按键约定：输入阶段 Enter 开始查询、Backspace 删除、ESC 返回主菜单；
              结果阶段 Enter 回到输入阶段重新查询、ESC 返回主菜单。
   两阶段用两层循环实现：外层 for(;;) 负责"查询—显示—再查询"的往复，
   内层负责逐字符编辑。 */
void views_history(const RecordList *records) {
    static const int cw[8] = { 4, 14, 16, 7, 7, 12, 5, 16 };
    const int ncol = 8;
    int totalw = ncol + 1, tx, i;
    wchar_t kw[NAME_BUF_SIZE] = L"";   /* 跨轮次保留关键字，方便只改一个字就重新查 */
    wchar_t hint[96] = L"";            /* 输入校验的错误提示，非空时替代计数文案显示 */
    if (records == NULL) return;
    for (i = 0; i < ncol; ++i) totalw += cw[i];
    tx = (UI_W - totalw) / 2;

    for (;;) {
        /* 阶段一：输入查询关键字 */
        for (;;) {
            int len, wcols, cx;
            ui_frame(L"历史记录查询", L"按玩家姓名查询");
            ui_center(3, L"请输入要查询的玩家姓名（支持部分匹配，留空则查询全部）", ATTR(COL_CYAN, COL_BLACK));
            ui_box(32, 7, 48, 3, ATTR(COL_CYAN, COL_BLACK), ATTR(COL_WHITE, COL_BLACK), 0);

            /* 编辑框用"先画已输入内容，再在末尾画一个反色块当光标"的方式模拟插入符，
               这样不必真的打开控制台光标（光标由 ui 模块统一隐藏）。 */
            len = (int)wcslen(kw);
            wcols = ui_text_width(kw);
            cx = 34;
            if (len == 0) {
                ui_putc(cx, 8, L' ', ATTR(COL_BLACK, COL_GRAY));            /* 空内容：只显示光标块 */
                ui_puts(cx + 2, 8, L"请输入姓名关键字", ATTR(COL_DGRAY, COL_BLACK));   /* 占位提示 */
            } else {
                ui_puts(cx, 8, kw, ATTR(COL_WHITE, COL_BLACK));
                ui_putc(cx + wcols, 8, L' ', ATTR(COL_BLACK, COL_GRAY));    /* 光标落在文字之后 */
            }

            ui_center(11, L"最多 16 列显示宽度（约 8 个汉字）；支持中英文、数字、下划线和短横线", ATTR(COL_GRAY, COL_BLACK));
            if (hint[0]) ui_center(13, hint, ATTR(COL_RED, COL_BLACK));     /* 有错误就提示错误 */
            else ui_printf(36, 13, ATTR(COL_GRAY, COL_BLACK), L"当前共有 %d 条成绩记录", records->count);
            ui_center(15, L"Enter 开始查询    Backspace 删除    ESC 返回主菜单", ATTR(COL_DGRAY, COL_BLACK));
            ui_flush();

            {
                int k = ui_wait_key();
                if (k == KEY_ESC) return;
                else if (k == KEY_ENTER) { hint[0] = L'\0'; break; }      /* 进入阶段二 */
                else if (k == KEY_BACKSPACE) {
                    if (len > 0) kw[len - 1] = L'\0';                       /* 删一个宽字符元素 */
                    hint[0] = L'\0';                                        /* 编辑后清掉旧提示 */
                } else if (k >= 32 && k != 127) {                          /* 过滤控制键与 DEL */
                    /* 三重校验：字符是否在白名单、缓冲区是否写满、显示宽度是否超限。
                       三者顺序有讲究——先判白名单，避免非法字符也算进宽度统计。 */
                    if (!input_char_allowed(k)) {
                        wcscpy(hint, L"仅支持中英文、数字、下划线和短横线");
                    } else if (len + 1 >= (int)(sizeof(kw) / sizeof(kw[0]))) {
                        wcscpy(hint, L"关键字长度已达上限");                /* 为结束符留 1 个位置 */
                    } else if (wcols + ch_cols((wchar_t)k) > NAME_MAX_COLS) {
                        wcscpy(hint, L"关键字过长：最多 16 列显示宽度");
                    } else {
                        kw[len] = (wchar_t)k;
                        kw[len + 1] = L'\0';                                /* 始终手动补结束符 */
                        hint[0] = L'\0';
                    }
                }
            }
        }

        /* 阶段二：查询并按时间倒序显示结果 */
        {
            const RecordNode **arr = NULL;
            int match_n = 0;
            int cap = records->count > 0 ? records->count : 1;   /* 容量至少为 1，避免 malloc(0) 的实现差异 */
            const RecordNode *p;

            /* 只申请一个指针数组，元素指向链表节点；这样排序不会动到原链表。
               申请失败走提示框后直接 return：查询界面无法进行，返回主菜单更合理。 */
            arr = (const RecordNode **)malloc(sizeof(*arr) * (size_t)cap);
            if (arr == NULL) {
                views_notice(L"历史记录查询", L"内存不足，无法完成查询", L"");
                return;
            }
            for (p = records->head; p != NULL; p = p->next) {
                if (name_contains(p->data.name, kw)) arr[match_n++] = p;
            }
            /* 对匹配结果按时间倒序插入排序
               记录数上限受文件条数限制，规模很小，插入排序实现简单且稳定；
               比较的是节点里的 data，交换的是指针，O(n^2) 在这里完全可接受。 */
            for (i = 1; i < match_n; ++i) {
                const RecordNode *key = arr[i];
                int j = i - 1;
                while (j >= 0 && cmp_time_desc(&arr[j]->data, &key->data) > 0) {
                    arr[j + 1] = arr[j];
                    --j;
                }
                arr[j + 1] = key;
            }

            for (;;) {
                ui_frame(L"历史记录查询", kw[0] ? L"查询结果 · 按时间倒序" : L"全部记录 · 按时间倒序");
                /* 副标题区分"按姓名查"与"查全部"，并把匹配条数写在最显眼处 */
                if (kw[0]) {
                    wchar_t head[128];
                    swprintf(head, 128, L"查询玩家：%ls    共匹配 %d 条记录", kw, match_n);
                    ui_center(2, head, ATTR(COL_CYAN, COL_BLACK));
                } else {
                    wchar_t head[128];
                    swprintf(head, 128, L"查询玩家：全部    共 %d 条记录", match_n);
                    ui_center(2, head, ATTR(COL_CYAN, COL_BLACK));
                }

                if (match_n == 0) {
                    /* 同样区分"查无此人"与"根本没有记录"，提示语给出下一步该怎么做 */
                    wchar_t m1[128];
                    if (kw[0]) swprintf(m1, 128, L"未找到玩家「%ls」的成绩记录", kw);
                    else wcscpy(m1, L"暂无任何成绩记录");
                    ui_center(10, m1, ATTR(COL_YELLOW, COL_BLACK));
                    ui_center(12, kw[0] ? L"请检查姓名是否正确，或按 Enter 重新输入" : L"完成一局游戏后成绩会自动保存在这里",
                              ATTR(COL_GRAY, COL_BLACK));
                } else {
                    static const wchar_t *heads[8] = {
                        L"序号", L"玩家", L"模式·难度", L"得分", L"正确率", L"击键/正确", L"连击", L"完成时间"
                    };
                    int shown = match_n > 10 ? 10 : match_n;   /* 与排行榜一致，单页最多 10 行 */
                    int cx, row;
                    WORD bar_attr = ATTR(COL_CYAN, COL_BLACK);

                    table_line(tx, 4, cw, ncol, 0, bar_attr);
                    cx = tx + 1;
                    for (i = 0; i < ncol; ++i) {
                        cell_center(cx, 5, cw[i], heads[i], ATTR(COL_CYAN, COL_BLACK));
                        cx += cw[i] + 1;
                    }
                    table_line(tx, 6, cw, ncol, 1, bar_attr);

                    for (row = 0; row < shown; ++row) {
                        const Record *r = &arr[row]->data;
                        int y = 7 + row;
                        wchar_t buf[64], mode[48], tbuf[32];
                        cx = tx;
                        ui_putc(cx++, y, L'│', bar_attr);

                        /* 序号是"本页显示顺序"，不是排行榜名次，所以用灰色弱化处理 */
                        swprintf(buf, 64, L"%d", row + 1);
                        cell_center(cx, y, cw[0], buf, ATTR(COL_DGRAY, COL_BLACK));
                        cx += cw[0]; ui_putc(cx++, y, L'│', bar_attr);

                        fit_put(cx + 1, y, r->name, cw[1] - 2, ATTR(COL_WHITE, COL_BLACK));
                        cx += cw[1]; ui_putc(cx++, y, L'│', bar_attr);

                        swprintf(mode, 48, L"%ls·%ls", words_lang_name((LangId)r->lang),
                                 words_level_info(r->level) ? words_level_info(r->level)->name : L"?");
                        cell_center(cx, y, cw[2], mode, ATTR(COL_WHITE, COL_BLACK));
                        cx += cw[2]; ui_putc(cx++, y, L'│', bar_attr);

                        swprintf(buf, 64, L"%d", r->score);
                        cell_center(cx, y, cw[3], buf, ATTR(COL_YELLOW, COL_BLACK));
                        cx += cw[3]; ui_putc(cx++, y, L'│', bar_attr);

                        swprintf(buf, 64, L"%.1f%%", records_accuracy(r));
                        cell_center(cx, y, cw[4], buf, ATTR(COL_WHITE, COL_BLACK));
                        cx += cw[4]; ui_putc(cx++, y, L'│', bar_attr);

                        /* 这一列直接给出原始计数 "正确/击键"，比百分比更容易核对 */
                        swprintf(buf, 64, L"%d/%d", r->keystrokes, r->correct);
                        cell_center(cx, y, cw[5], buf, ATTR(COL_WHITE, COL_BLACK));
                        cx += cw[5]; ui_putc(cx++, y, L'│', bar_attr);

                        swprintf(buf, 64, L"x%d", r->max_combo);
                        cell_center(cx, y, cw[6], buf, ATTR(COL_DGRAY, COL_BLACK));
                        cx += cw[6]; ui_putc(cx++, y, L'│', bar_attr);

                        /* 末参数 1 表示带日期显示，方便按时间回看历史 */
                        records_format_time(r->timestamp, tbuf, 32, 1);
                        cell_center(cx, y, cw[7], tbuf, ATTR(COL_GRAY, COL_BLACK));
                        cx += cw[7]; ui_putc(cx, y, L'│', bar_attr);
                    }
                    table_line(tx, 7 + shown, cw, ncol, 2, bar_attr);

                    /* 超过一页时明确告知"还有更多"，避免玩家误以为记录丢失 */
                    if (match_n > shown) {
                        wchar_t note[128];
                        swprintf(note, 128, L"共匹配 %d 条记录，仅显示最近 %d 条", match_n, shown);
                        ui_center(19, note, ATTR(COL_YELLOW, COL_BLACK));
                    }
                }

                ui_center(23, L"Enter 重新查询    ESC 返回主菜单", ATTR(COL_DGRAY, COL_BLACK));
                ui_flush();

                {
                    int k = ui_wait_key();
                    if (k == KEY_ESC) { free(arr); return; }   /* 两条返回路径都要释放数组 */
                    if (k == KEY_ENTER) break;   /* 回到输入阶段重新查询 */
                }
            }
            free(arr);   /* 正常返回外层循环前同样释放，防止反复查询造成泄漏 */
        }
    }
}

/* ---------- 词库预览 ---------- */

/* 内置词库预览：按语言 × 难度浏览所有词条，方便确认词库内容是否正确。
   绘制区域：第 2~3 行为说明与统计，第 5~21 行为列表框（内宽 104 列）。
   按键约定：← / → 切换语言，1~4 切换难度，ESC 返回主菜单。
   自动换行策略：词条用 " · " 分隔串成一行，超出右边界就回车到下一行；
   一旦纵坐标超过 20 就跳出循环，用"越界保护"代替滚动，
   因为筛选后的词条数有限，宁可少显示几个也不能画到框外破坏界面。 */
void views_wordbook(void) {
    int lang = LANG_EN, level = 1;   /* 初始显示英文·入门 */
    for (;;) {
        const LevelInfo *info = words_level_info(level);
        int cnt = words_count((LangId)lang, level);
        int i, x = 7, y = 7;          /* 列表从框内第 (7,7) 个画布格开始 */

        ui_frame(L"内置词库预览", L"词库管理");
        ui_center(2, L"← / → 切换语言        1~4 切换难度        ESC 返回主菜单", ATTR(COL_GRAY, COL_BLACK));
        ui_printf(7, 3, ATTR(COL_CYAN, COL_BLACK), L"当前词库：%ls · %ls %ls    共 %d 条词条",
                  words_lang_name((LangId)lang), info->name, info->stars, cnt);
        ui_box(4, 5, 104, 17, ATTR(COL_CYAN, COL_BLACK), ATTR(COL_WHITE, COL_BLACK), 0);
        ui_puts(8, 5, L" 词条列表 ", ATTR(COL_YELLOW, COL_BLACK));   /* 压住上边框做标题 */

        for (i = 0; i < cnt; ++i) {
            const wchar_t *w = words_get((LangId)lang, level, i);
            int ww;
            if (w == NULL) continue;         /* 越界/异常返回时跳过，不让空指针进入绘制 */
            ww = ui_text_width(w);           /* 按显示列而非字符数计算，汉字要算 2 列 */
            if (x + ww > 106) { x = 7; ++y; }   /* 右边界 106 是框内可用列的边缘 */
            if (y > 20) break;   /* 越界保护 */
            ui_puts(x, y, w, ATTR(COL_WHITE, COL_BLACK));
            x += ww;
            if (i < cnt - 1) {
                ui_puts(x + 1, y, L"·", ATTR(COL_DGRAY, COL_BLACK));
                x += 3;                      /* 分隔符占 " · " 共 3 列 */
            }
        }
        ui_center(23, L"所有词条均不含空格字符（空格键专用于暂停游戏）", ATTR(COL_DGRAY, COL_BLACK));
        ui_flush();

        {
            int k = ui_wait_key();
            if (k == KEY_ESC) return;
            if (k == KEY_LEFT || k == KEY_RIGHT) lang = (lang == LANG_EN) ? LANG_ZH : LANG_EN;   /* 两种语言互切 */
            else if (k >= L'1' && k <= L'4') level = k - L'0';
        }
    }
}

/* ---------- 游戏帮助 ---------- */

/* 帮助文本行：用 style 区分排版级别，避免把颜色和缩进散落在绘制代码里。
   style: 0=小标题 1=正文 2=补充说明 99=空行占位 */
typedef struct {
    int style;            /* 0=标题 1=正文 2=补充说明 */
    const wchar_t *text;
} HelpLine;

/* 帮助第 1 页：游戏目标、操作说明、正确判定 */
static const HelpLine HELP_P1[] = {
    { 0, L"一、游戏目标" },
    { 1, L"在限定时间内尽可能快速、准确地输入屏幕显示的中英文词条，程序对每次按键实时判定正误。" },
    { 99, L"" },
    { 0, L"二、操作说明" },
    { 1, L"· 菜单界面：↑ / ↓ 移动光标，Enter 确认；也可按数字快捷键选择，ESC 返回上一级。" },
    { 1, L"· 游戏界面：直接按键输入当前字符；按 [空格] 暂停 / 继续；按 [ESC] 立即退出本局。" },
    { 1, L"· 输入错误时字符不会前进，直接输入正确字符即可，无需按退格键。" },
    { 1, L"· 中文词条请切换到中文输入法；英文词条与符号建议切换到英文输入状态。" },
    { 1, L"· 暂停期间计时停止；按 ESC 退出后本局成绩不保存。" },
    { 99, L"" },
    { 0, L"三、正确判定" },
    { 1, L"· 已正确输入的字符显示为绿色，当前待输入字符以反色方块突出显示。" },
    { 1, L"· 输入错误时当前字符红色闪烁并提示正确字符，同时连击清零。" },
    { 1, L"· 完整输入一个词条后自动切换下一个词条，并获得词条奖励分。" },
    { 99, L"" },
    { 2, L"· 窗口被缩小到无法完整显示界面时，程序会给出提示，放大窗口后自动恢复。" }
};

/* 帮助第 2 页：难度倍率、计分规则、评级标准、数据保存说明 */
static const HelpLine HELP_P2[] = {
    { 0, L"四、难度与得分倍率" },
    { 1, L"· 入门：限时 60 秒，倍率 ×1.0，短单词 / 常用词语。" },
    { 1, L"· 进阶：限时 45 秒，倍率 ×1.2，大小写混合 / 四字成语。" },
    { 1, L"· 高手：限时 35 秒，倍率 ×1.5，数字与符号 / 诗词名句。" },
    { 1, L"· 大师：限时 25 秒，倍率 ×2.0，综合长串 / 名篇长句。" },
    { 99, L"" },
    { 0, L"五、计分规则" },
    { 1, L"· 基础分：每正确输入 1 个字符得 10 分 × 难度倍率。" },
    { 1, L"· 连击奖励：连续正确时，每满 10 连击该字符额外 +1 分，最高额外 +5 分。" },
    { 1, L"· 词条奖励：完整输对一个词条额外获得 30 分 × 难度倍率。" },
    { 1, L"· 错误输入：连击清零，不扣分，最终得分不会为负。" },
    { 99, L"" },
    { 0, L"六、评级标准" },
    { 1, L"· S 级 ≥2400 分（神级表现）  · A 级 ≥1600 分（优秀）  · B 级 ≥1000 分（良好）" },
    { 1, L"· C 级 ≥500 分（及格）  · D 级 <500 分（继续加油）" },
    { 99, L"" },
    { 0, L"七、成绩与数据" },
    { 1, L"· 每局成绩自动保存到程序目录 data/records.txt，排行榜按得分、正确率、用时排序。" },
    { 2, L"· 排行榜支持按 0~4 筛选难度，历史记录支持按姓名模糊查询。" }
};

/* 游戏帮助：两页文本逐行输出，按任意键翻页，ESC 返回。
   行高固定为 1 行，y 从 3 到 21；style==99 的空行"占了 y 但不画内容"，
   所以 continue 之前 y 已被 for 的 ++y 推进，视觉上就形成段落间距。
   两页的页长用 sizeof/sizeof 在编译期算好，增删文本行无需改代码。 */
void views_help(void) {
    int page = 0;
    static const HelpLine *pages[2] = { HELP_P1, HELP_P2 };
    static const int page_lines[2] = {
        (int)(sizeof(HELP_P1) / sizeof(HELP_P1[0])),
        (int)(sizeof(HELP_P2) / sizeof(HELP_P2[0]))
    };
    for (;;) {
        const HelpLine *lines = pages[page];
        int n = page_lines[page], i, y = 3;
        ui_frame(L"游戏帮助", page == 0 ? L"第 1 / 2 页" : L"第 2 / 2 页");
        for (i = 0; i < n && y <= 21; ++i, ++y) {   /* y<=21 防止文本顶出画布 */
            if (lines[i].style == 99) continue;     /* 空行：跳过绘制但保留行高 */
            if (lines[i].style == 0) ui_puts(6, y, lines[i].text, ATTR(COL_YELLOW, COL_BLACK));
            else if (lines[i].style == 1) ui_puts(6, y, lines[i].text, ATTR(COL_WHITE, COL_BLACK));
            else ui_puts(6, y, lines[i].text, ATTR(COL_GRAY, COL_BLACK));
        }
        ui_center(23, L"按任意键切换页面    ESC 返回主菜单", ATTR(COL_DGRAY, COL_BLACK));
        ui_flush();

        {
            int k = ui_wait_key();
            if (k == KEY_ESC) return;
            page = 1 - page;   /* 两页互切：0->1、1->0 */
        }
    }
}

/* ---------- 清空记录 ---------- */

/* 清空全部成绩记录（危险操作，带二次确认）。
   参数 records 要清空的成绩链表，NULL 时直接返回。
   流程：无记录 → 提示无需清空；有记录 → 弹确认框（默认不删）→ 落盘 → 清内存。
   关键点：先构造一个空表并调用 records_save 写盘，只有写成功才 records_clear。
   若顺序反过来（先清内存再写盘），一旦写盘失败（文件被占用、磁盘满、只读），
   内存里已经没有数据，磁盘上却还是旧记录，两边状态就永久不一致了。 */
void views_clear_records(RecordList *records) {
    wchar_t q[128], err[256], msg[384];
    RecordList empty;
    if (records == NULL) return;
    if (records->count == 0) {
        views_notice(L"清空成绩记录", L"当前没有任何成绩记录，无需清空", L"");
        return;
    }
    swprintf(q, 128, L"确定要清空全部 %d 条成绩记录吗？此操作不可恢复！", records->count);
    if (!views_confirm(L"清空成绩记录", q)) return;   /* 玩家选择取消，什么都不做 */

    /* 先确认空记录文件能够保存，再清除内存数据，避免失败时两边状态不一致 */
    records_init(&empty);
    if (records_save(&empty, err, 256) == 0) {
        records_clear(records);
        views_notice(L"清空成绩记录", L"已清空全部成绩记录", L"排行榜与历史记录均已重置");
    } else {
        /* 失败时保留原内存数据，把底层错误原因原样展示给玩家便于自查 */
        swprintf(msg, 384, L"清空失败：%ls", err);
        views_notice(L"清空成绩记录", msg, L"原成绩记录已保留，请检查文件权限或磁盘空间");
    }
}
