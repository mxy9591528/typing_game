/*******************************************************************************
 * 文件：records.h
 * 作用：成绩记录的数据结构、链表操作与文件持久化接口。
 *
 * 说明：
 *   1. 一条成绩用 Record 结构体表示；多条成绩用单向链表 RecordList 保存，
 *      便于随时插入新记录、整体排序与释放。
 *   2. 成绩文件是纯文本（UTF-8），每行一条记录，字段之间用 '|' 分隔，
 *      便于人工查看，也便于读取时逐字段校验。
 *   3. 排行榜使用链表归并排序，时间复杂度 O(n log n)；
 *      历史记录则按完成时间倒序排列。
 ******************************************************************************/

#ifndef RECORDS_H
#define RECORDS_H

#include <wchar.h>
#include <stddef.h>
#include "words.h"

#define NAME_MAX_COLS 16             /* 玩家姓名允许的最大显示宽度（列，汉字算 2 列） */
#define NAME_BUF_SIZE 32             /* 姓名缓冲区长度（宽字符个数，含结束符） */

/* 单条成绩记录。字段顺序与成绩文件中的字段顺序一致 */
typedef struct {
    wchar_t name[NAME_BUF_SIZE];     /* 玩家姓名（宽字符，支持中文） */
    int lang;                        /* 语言模式：1 英文 / 2 中文 / 3 混合 */
    int level;                       /* 难度：1~4 */
    int score;                       /* 最终得分（字符分 + 词条奖励分） */
    int keystrokes;                  /* 击键总数（每次有效字符输入计 1 次） */
    int correct;                     /* 正确字符数 */
    int errors;                      /* 错误字符数（keystrokes = correct + errors） */
    int max_combo;                   /* 本局最高连击 */
    int items_done;                  /* 完整输入的词条个数 */
    int elapsed_ms;                  /* 有效用时（毫秒），已扣除暂停时间 */
    long long timestamp;             /* 完成时刻（time_t 秒数），用于排序与显示 */
} Record;

/* 成绩链表节点：数据 + 指向下一个节点的指针 */
typedef struct RecordNode {
    Record data;
    struct RecordNode *next;
} RecordNode;

/* 成绩链表头：head 指向第一个节点，count 记录节点总数（避免每次遍历计数） */
typedef struct {
    RecordNode *head;
    int count;
} RecordList;

/* 排序模式 */
typedef enum {
    SORT_BY_SCORE = 0,   /* 排行榜：得分降序 → 正确率降序 → 用时升序 → 完成时间升序 */
    SORT_BY_TIME = 1     /* 历史记录：完成时间降序（最近的在前） */
} RecordSortMode;

/* 依据可执行文件所在目录，拼出数据目录 data 与成绩文件 data/records.txt
   的完整路径。成功（或目录已存在）返回 0，失败返回 -1。 */
int  records_init_path(void);

/* 返回成绩文件的完整路径（宽字符），需先调用 records_init_path */
const wchar_t *records_file_path(void);

/* 从成绩文件读取全部记录并追加到 list。
   文件不存在视为“空记录”并返回 0；有损坏行时跳过并通过 skipped 返回条数；
   打开失败或内存不足返回 -1，且不会在 list 中留下半截数据。 */
int  records_load(RecordList *list, int *skipped);

/* 把整条链表写入成绩文件：先写临时文件 records.tmp，
   成功后再替换正式文件，避免写入中断损坏原有成绩。
   成功返回 0；失败返回 -1，并把原因写入 err 缓冲区。 */
int  records_save(const RecordList *list, wchar_t *err, size_t err_cap);

/* 把链表初始化为空表（head = NULL，count = 0） */
void records_init(RecordList *list);

/* 复制一条记录并追加到链表尾部，返回新节点；内存不足返回 NULL */
RecordNode *records_add(RecordList *list, const Record *rec);

/* 释放全部节点但保留链表结构（等价于清空，可继续使用） */
void records_clear(RecordList *list);

/* 释放全部节点并把链表重置为空表，程序退出时调用 */
void records_free(RecordList *list);

/* 按指定模式对链表排序（内部使用递归归并排序，不申请额外数组） */
void records_sort(RecordList *list, RecordSortMode mode);

/* 计算某节点在“按得分排序”后的名次（1 起）。
   会先按 SORT_BY_SCORE 排序再查找，找不到返回 0。 */
int  records_rank_of(const RecordList *list, const RecordNode *node);

/* 正确率（%）= 正确数 / 击键数 × 100；击键数为 0 时返回 0 */
double records_accuracy(const Record *rec);

/* 速度（字符/分钟）= 正确数 / 有效用时 × 60000；用时为 0 时返回 0 */
double records_cpm(const Record *rec);

/* 把时间戳格式化成可读文本。
   with_year 非 0 输出“2026-12-28 09:30”，否则输出“12-28 09:30”。 */
void records_format_time(long long timestamp, wchar_t *buf, size_t cap, int with_year);

#endif /* RECORDS_H */
