/*******************************************************************************
 * 文件：main.c
 * 作用：程序入口、主菜单绘制与功能调度。
 *
 * 程序结构：
 *   main 负责“准备环境 → 读取成绩 → 循环显示主菜单 → 按选择调用对应模块”。
 *   真正的功能都放在各自模块中（game/views/records/words/ui），
 *   因此本文件只做流程控制，不出现具体的游戏或绘图细节。
 *
 * 主菜单的交互约定：
 *   ↑/↓ 移动光标，数字键 1~7 直接选中，Enter 确认，Esc 请求退出。
 ******************************************************************************/

#include "ui.h"
#include "words.h"
#include "records.h"
#include "game.h"
#include "views.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wchar.h>

/* 绘制主菜单：左侧功能菜单，右侧数据概览。
   参数 records 为当前成绩链表，sel 为当前高亮的菜单项下标（0~6），
   note 为页面底部的提示信息（可为空）。
   本函数只负责把内容写进逻辑画布，真正的输出由调用处的 ui_flush 完成。 */
static void draw_main_menu(const RecordList *records, int sel, const wchar_t *note) {
    static const wchar_t *items[7] = {
        L"开始游戏", L"排行榜", L"历史记录", L"词库预览", L"游戏帮助", L"清空记录", L"退出游戏"
    };
    static const wchar_t *descs[7] = {
        L"选择语言与难度，开始计时挑战",
        L"查看按得分排序的 Top 10",
        L"按玩家姓名查询历史成绩",
        L"浏览各难度内置的中英文词条",
        L"操作说明、计分规则与评级标准",
        L"删除全部历史成绩（需确认）",
        L"保存并退出程序"
    };
    int i, total = 0, best_score = 0, best_combo = 0;
    long long latest_ts = -1;
    wchar_t best_name[NAME_BUF_SIZE] = L"暂无";
    wchar_t recent_name[NAME_BUF_SIZE] = L"暂无";
    const RecordNode *p;

    /* 一次遍历同时统计四项概览数据：
       记录总数、最高得分（含对应玩家）、最高连击、最近完成的玩家。
       链表长度通常只有几十条，因此直接用一次线性扫描即可。 */
    if (records != NULL) {
        total = records->count;
        for (p = records->head; p != NULL; p = p->next) {
            if (p->data.score > best_score) {
                best_score = p->data.score;
                /* 用 wcsncpy 并手动补结束符，防止姓名恰好占满缓冲区时没有 '\0' */
                wcsncpy(best_name, p->data.name, NAME_BUF_SIZE - 1);
                best_name[NAME_BUF_SIZE - 1] = L'\0';
            }
            if (p->data.max_combo > best_combo) best_combo = p->data.max_combo;
            if (p->data.timestamp > latest_ts) {
                latest_ts = p->data.timestamp;
                wcsncpy(recent_name, p->data.name, NAME_BUF_SIZE - 1);
                recent_name[NAME_BUF_SIZE - 1] = L'\0';
            }
        }
    }

    ui_frame(L"中英文打字游戏", L"C语言课程设计 · TYPING GAME");
    ui_center(2, L"中 英 文 打 字 游 戏", ATTR(COL_YELLOW, COL_BLACK));
    ui_center(3, L"T Y P I N G   M A S T E R", ATTR(COL_CYAN, COL_BLACK));
    ui_center(4, L"指尖飞舞 · 速度与准确率的双重挑战", ATTR(COL_GRAY, COL_BLACK));

    /* 左侧功能菜单：选中项整行反白显示，右侧同时显示该功能的简要说明 */
    ui_box(4, 6, 58, 15, ATTR(COL_CYAN, COL_BLACK), ATTR(COL_WHITE, COL_BLACK), 0);
    ui_puts(9, 6, L" 功能菜单 ", ATTR(COL_YELLOW, COL_BLACK));
    for (i = 0; i < 7; ++i) {
        int y = 8 + i;
        if (i == sel) {
            ui_fill(5, y, 56, 1, L' ', ATTR(COL_WHITE, COL_DBLUE));
            ui_printf(7, y, ATTR(COL_YELLOW, COL_DBLUE), L"[%d]", i + 1);
            ui_puts(12, y, items[i], ATTR(COL_WHITE, COL_DBLUE));
            ui_puts(23, y, descs[i], ATTR(COL_WHITE, COL_DBLUE));
        } else {
            ui_printf(7, y, ATTR(COL_YELLOW, COL_BLACK), L"[%d]", i + 1);
            ui_puts(12, y, items[i], ATTR(COL_WHITE, COL_BLACK));
            ui_puts(23, y, descs[i], ATTR(COL_GRAY, COL_BLACK));
        }
    }
    ui_puts(7, 18, L"↑ / ↓ 选择   Enter 确认   数字键 1-7 直选", ATTR(COL_DGRAY, COL_BLACK));

    /* 右侧数据概览：无记录时显示“暂无”，避免出现 0 分、空姓名等容易误解的内容 */
    ui_box(64, 6, 44, 15, ATTR(COL_CYAN, COL_BLACK), ATTR(COL_WHITE, COL_BLACK), 0);
    ui_puts(69, 6, L" 数据概览 ", ATTR(COL_YELLOW, COL_BLACK));
    ui_puts(67, 8, L"记录总数", ATTR(COL_GRAY, COL_BLACK));
    ui_printf(81, 8, ATTR(COL_WHITE, COL_BLACK), L"%d 条", total);
    ui_puts(67, 9, L"最高得分", ATTR(COL_GRAY, COL_BLACK));
    if (total > 0) ui_printf(81, 9, ATTR(COL_YELLOW, COL_BLACK), L"%d 分", best_score);
    else ui_puts(81, 9, L"暂无", ATTR(COL_DGRAY, COL_BLACK));
    ui_puts(67, 10, L"最高连击", ATTR(COL_GRAY, COL_BLACK));
    if (total > 0) ui_printf(81, 10, ATTR(COL_GREEN, COL_BLACK), L"x%d", best_combo);
    else ui_puts(81, 10, L"暂无", ATTR(COL_DGRAY, COL_BLACK));
    ui_puts(67, 11, L"最佳玩家", ATTR(COL_GRAY, COL_BLACK));
    ui_puts(81, 11, best_name, ATTR(COL_WHITE, COL_BLACK));
    ui_puts(67, 12, L"最近玩家", ATTR(COL_GRAY, COL_BLACK));
    ui_puts(81, 12, recent_name, ATTR(COL_WHITE, COL_BLACK));

    for (i = 67; i <= 104; ++i) ui_putc(i, 13, L'─', ATTR(COL_DGRAY, COL_BLACK));  /* 分隔线 */
    ui_puts(67, 14, L"计分速览", ATTR(COL_CYAN, COL_BLACK));
    ui_puts(67, 15, L"正确字符 10 分 × 难度倍率", ATTR(COL_GRAY, COL_BLACK));
    ui_puts(67, 16, L"连击最高额外 +5 分 / 字符", ATTR(COL_GRAY, COL_BLACK));
    ui_puts(67, 17, L"完成词条 30 分 × 难度倍率", ATTR(COL_GRAY, COL_BLACK));
    ui_puts(67, 18, L"错误仅清零连击，不扣分", ATTR(COL_GRAY, COL_BLACK));
    ui_puts(67, 19, L"数据文件：data/records.txt", ATTR(COL_DGRAY, COL_BLACK));

    ui_center(22, L"提示：所有词条均不含空格，空格键在游戏中用于暂停 / 继续", ATTR(COL_DGRAY, COL_BLACK));
    if (note != NULL && note[0] != L'\0')
        ui_center(23, note, ATTR(COL_YELLOW, COL_BLACK));
    else
        ui_center(23, L"结构化程序设计 · 模块化实现 · 文件持久化 · 链表归并排序", ATTR(COL_DGRAY, COL_BLACK));
}

/* 程序入口。
   整体流程：
     1. 初始化控制台（失败说明当前不是交互式控制台，直接退出）；
     2. 初始化随机种子并读取成绩文件，遇到损坏行只提示、不中断；
     3. 进入主菜单循环，按用户选择调用各功能模块；
     4. 退出前释放链表并恢复控制台状态。
   返回值：0 表示正常退出，1 表示控制台初始化失败。 */
int main(void) {
    RecordList records;                 /* 全部成绩记录（单向链表） */
    wchar_t note[256] = L"";            /* 主菜单底部的一次性提示，如“已跳过 N 行” */
    int skipped = 0, load_ret, sel = 0; /* skipped：损坏行数；load_ret：读取结果；sel：当前选中项 */

    /* 控制台是唯一输出方式，非交互环境（如重定向到文件）直接报错退出 */
    if (ui_init() != 0) {
        fprintf(stderr, "Error: this program must be run in an interactive Windows console "
                        "(cmd, PowerShell or Windows Terminal).\n");
        return 1;
    }

    /* 以当前时间、开机毫秒数与进程号混合作为随机种子 */
    words_seed((unsigned int)time(NULL) ^ (unsigned int)GetTickCount() ^ (unsigned int)GetCurrentProcessId());

    /* 读取成绩：先确定数据文件路径，再加载内容。
       两种失败情况分开提示——路径/文件读取失败，或部分行损坏被跳过；
       无论哪种情况都不阻止程序启动，保证“环境异常也能玩”。 */
    records_init(&records);
    load_ret = records_init_path();
    if (load_ret == 0) load_ret = records_load(&records, &skipped);
    if (load_ret != 0) {
        views_notice(L"读取成绩文件", L"成绩文件无法读取，本次将以空记录启动",
                     L"请检查文件权限；新成绩会在本局结束后尝试保存");
    } else if (skipped > 0) {
        wchar_t m[160];
        swprintf(m, 160, L"已自动跳过 %d 行损坏的成绩记录，其余记录正常加载", skipped);
        views_notice(L"读取成绩文件", m, L"成绩文件位于 data/records.txt");
        swprintf(note, 256, L"数据提示：本次启动已跳过 %d 行损坏记录", skipped);
    }
    records_sort(&records, SORT_BY_SCORE);   /* 统一按排行榜规则排序，后续页面直接使用 */

    /* 主菜单循环：每次循环重绘一次界面，然后阻塞等待一个按键 */
    for (;;) {
        int k;
        draw_main_menu(&records, sel, note);
        ui_flush();                          /* 只刷新变化过的字符，避免闪烁 */
        k = ui_wait_key();

        /* 上下键循环移动光标：用取模实现首尾相接 */
        if (k == KEY_UP) { sel = (sel + 6) % 7; continue; }
        if (k == KEY_DOWN) { sel = (sel + 1) % 7; continue; }
        if (k == KEY_ESC) {
            if (views_confirm(L"退出游戏", L"确定要退出打字游戏吗？")) break;
            continue;                        /* 取消退出则保持原选中项继续循环 */
        }
        /* 数字键直选：先把光标移到对应项，再走统一的 Enter 分支执行 */
        if (k >= L'1' && k <= L'7') sel = k - L'1';
        else if (k != KEY_ENTER) continue;   /* 其他按键忽略 */

        switch (sel) {
            case 0:
                game_start(&records);        /* 完整的一局游戏，内部自行保存成绩 */
                break;
            case 1:
                records_sort(&records, SORT_BY_SCORE);   /* 进榜前重新排序，保证顺序正确 */
                views_leaderboard(&records, NULL);
                break;
            case 2:
                views_history(&records);
                break;
            case 3:
                views_wordbook();
                break;
            case 4:
                views_help();
                break;
            case 5:
                views_clear_records(&records);   /* 二次确认 + 先写空文件再清内存 */
                note[0] = L'\0';                 /* 清空后“跳过损坏行”的旧提示已无意义 */
                break;
            case 6:
                if (views_confirm(L"退出游戏", L"确定要退出打字游戏吗？")) goto done;
                break;
            default:
                break;
        }
    }

/* 退出收尾：先释放链表，再画一屏告别信息，
   最后调用 ui_shutdown 还原控制台的光标、颜色、标题与输入模式。 */
done:
    records_free(&records);
    ui_frame(L"退出游戏", L"");
    ui_center(10, L"感谢游玩中英文打字游戏！", ATTR(COL_YELLOW, COL_BLACK));
    ui_center(12, L"成绩已保存在程序目录的 data/records.txt 中", ATTR(COL_GRAY, COL_BLACK));
    ui_center(15, L"再见，期待你的下一次挑战！", ATTR(COL_CYAN, COL_BLACK));
    ui_flush();
    ui_sleep_ms(600);
    ui_shutdown();
    return 0;
}
