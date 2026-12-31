/*******************************************************************************
 * 文件：records.c
 * 作用：成绩记录的保存、读取、校验、统计与排序。
 *
 * 数据文件格式（UTF-8 文本，每行一条记录，字段用 '|' 分隔）：
 *   # 注释行（以 # 开头，读取时忽略）
 *   姓名|语言|难度|得分|击键数|正确数|错误数|最高连击|完成词条数|用时毫秒|完成时间戳
 *
 * 健壮性设计的三个要点：
 *   1. 读取时逐行严格校验：字段个数、数值范围、编码合法性、统计量之间的一致性，
 *      任何一行不合格就整行跳过，不让“脏数据”进入链表；
 *   2. 保存时先写 records.tmp，成功后再整体替换 records.txt，
 *      即使写到一半断电或磁盘写满，原有成绩也不会被破坏；
 *   3. 链表操作全部检查空指针与 malloc 返回值，内存不足时回滚成空表，
 *      不会留下“半截链表”。
 ******************************************************************************/

#include "records.h"

#include <windows.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wchar.h>

/* 三个全局路径：数据目录、正式成绩文件、写入用的临时文件。
   records_init_path 只计算一次，之后各模块通过 records_file_path 查询。
   注意：这些是静态缓冲区，只在程序启动/保存时写入，运行期间只读。 */
static wchar_t g_data_dir[MAX_PATH];   /* 例如 D:\typing_game\data */
static wchar_t g_file_path[MAX_PATH];  /* 例如 D:\typing_game\data\records.txt */
static wchar_t g_tmp_path[MAX_PATH];   /* 例如 D:\typing_game\data\records.tmp */

/* 返回成绩文件完整路径。未初始化时返回空字符串，调用者可据此判断。 */
const wchar_t *records_file_path(void) {
    return g_file_path;
}

/* 计算数据文件路径。
   以“可执行文件所在目录”为基准，而不是当前工作目录，
   这样从任意路径启动程序，成绩都会保存在程序自己的 data 目录中（便于便携使用）。
   任何一步拼接失败都返回 -1，避免后续用无效路径读写文件。 */
int records_init_path(void) {
    wchar_t exe[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);

    if (n > 0 && n < MAX_PATH) {
        /* 去掉可执行文件名，只保留目录部分 */
        wchar_t *p = wcsrchr(exe, L'\\');
        if (p == NULL) p = wcsrchr(exe, L'/');
        if (p != NULL) *p = L'\0';
        if (swprintf(g_data_dir, MAX_PATH, L"%ls\\data", exe) < 0) {
            wcscpy(g_data_dir, L"data");   /* 极端情况下退化为相对目录 */
        }
    } else {
        wcscpy(g_data_dir, L"data");
    }
    if (swprintf(g_file_path, MAX_PATH, L"%ls\\records.txt", g_data_dir) < 0) {
        g_file_path[0] = L'\0';
        return -1;
    }
    if (swprintf(g_tmp_path, MAX_PATH, L"%ls\\records.tmp", g_data_dir) < 0) {
        g_tmp_path[0] = L'\0';
        return -1;
    }
    return 0;
}

/* 确保数据目录存在（已存在视为成功）。
   三种情况分别处理：
     - 路径已被目录占用：直接成功；
     - 路径被同名文件占用：无法创建目录，视为失败；
     - 路径不存在：尝试创建，创建时若被其他进程抢先创建也视为成功。 */
static int ensure_data_dir(void) {
    DWORD attr = GetFileAttributesW(g_data_dir);
    if (attr != INVALID_FILE_ATTRIBUTES) {
        return (attr & FILE_ATTRIBUTE_DIRECTORY) ? 0 : -1; /* 被同名文件占用视为失败 */
    }
    if (CreateDirectoryW(g_data_dir, NULL)) return 0;
    return (GetLastError() == ERROR_ALREADY_EXISTS) ? 0 : -1;
}

/* 以 UTF-8 编码把宽字符串写入文件（不含结尾的 '\0'）。
   流程：先问需要多少字节 → 检查是否超出固定缓冲区 → 真正转换 → 一次写入。
   返回值：0 成功；-1 失败（内容为空视为成功但什么也不写）。
   之所以不用 fputws，是因为文本模式会受当前区域设置影响，容易出现乱码。 */
static int write_utf8(FILE *fp, const wchar_t *w) {
    char buf[1024];
    int need = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    if (need <= 1) return 0;
    if (need > (int)sizeof(buf)) return -1;
    if (WideCharToMultiByte(CP_UTF8, 0, w, -1, buf, need, NULL, NULL) != need) return -1;
    return fwrite(buf, 1, (size_t)(need - 1), fp) == (size_t)(need - 1) ? 0 : -1;
}

/* 把链表初始化为空表。允许传入 NULL（直接返回），
   这样调用者不必在每次使用前都做判空。 */
void records_init(RecordList *list) {
    if (list == NULL) return;
    list->head = NULL;
    list->count = 0;
}

/* 校验从文件读入的姓名：长度、控制字符、竖线分隔符、显示宽度。
   姓名是最不可信的字段（来自文本文件），因此规则最严：
     - 不能为空，也不能占满整个缓冲区（必须留出结束符位置）；
     - 不能含控制字符（会破坏界面）或 '|'（会破坏字段分隔）；
     - 显示宽度不能超过 NAME_MAX_COLS 列，汉字按 2 列计算。 */
static int valid_name_w(const wchar_t *s) {
    size_t len, i;
    int cols = 0;
    if (s == NULL) return 0;
    len = wcslen(s);
    if (len == 0 || len >= NAME_BUF_SIZE) return 0;
    for (i = 0; i < len; ++i) {
        wchar_t c = s[i];
        if (c < 32 || c == 127 || c == L'|') return 0;
        cols += (c >= 0x2E80) ? 2 : 1;   /* 0x2E80 起为 CJK 区段，汉字等占两列 */
    }
    return cols >= 1 && cols <= NAME_MAX_COLS;
}

/* 严格解析十进制整数：不允许空格、正号或多余字符。
   相比 atoi，这里额外做了三件事：
     1. 用 end 指针确认整个字段都被消费（"12abc" 会被判为非法）；
     2. 检查 errno，识别溢出；
     3. 检查 [minv, maxv] 范围，把明显不合理的值挡在外面。
   这样即使有人手工编辑成绩文件，也无法把异常数值送进程序。 */
static int parse_ll(const wchar_t *s, long long minv, long long maxv, long long *out) {
    wchar_t *end = NULL;
    long long v;
    if (s == NULL || *s == L'\0') return 0;
    if (*s == L' ' || *s == L'+') return 0;
    errno = 0;
    v = wcstoll(s, &end, 10);
    if (errno != 0 || end == s || *end != L'\0') return 0;
    if (v < minv || v > maxv) return 0;
    *out = v;
    return 1;
}

/* 解析一行成绩记录，字段格式：
   name|lang|level|score|keystrokes|correct|errors|max_combo|items_done|elapsed_ms|timestamp

   实现步骤：
     1. 就地按 '|' 切分，把分隔符改写为 '\0'，fields[] 按顺序记录各字段起点；
        这样不需要额外的拷贝缓冲区，原行内容会被修改（调用者不关心）。
     2. 字段数必须正好 11 个，多了少了都判为损坏行；
     3. 姓名单独校验，其余 10 个字段逐个做“范围 + 严格数字”检查；
     4. 最后做统计量一致性检查，拦截自相矛盾的数据。

   数组下标与字段的对应关系（v[0] 未使用，因为姓名单独处理）：
     v[1]语言 v[2]难度 v[3]得分 v[4]击键数 v[5]正确数
     v[6]错误数 v[7]最高连击 v[8]完成词条数 v[9]用时 v[10]时间戳
   下面的 minv/maxv 表与之一一对应，修改范围只需改这两行。 */
static int parse_record_line(wchar_t *line, Record *out) {
    wchar_t *fields[12];
    int n = 0;
    wchar_t *p = line;
    long long v[11];
    /* 各字段的取值下限 / 上限，顺序与上面的字段表一致。
       minv[0] 与 maxv[0] 是占位（姓名单独校验），真正生效的是下标 1~10：
         1 语言 1~3        2 难度 1~4        3~7 各项计数 0~1 亿
         8 完成词条数 ≤ 1000 万            9 用时 ≤ 36000000 毫秒（10 小时）
         10 完成时间戳 ≤ 4102444800（即 2100-01-01 00:00:00 UTC）
       上限取得比较宽松，目的是拦住"明显不可能"的值，而不是精确约束玩法。 */
    static const long long minv[11] = { 0, 1, 1, 0, 0, 0, 0, 0, 0, 0, 1 };
    static const long long maxv[11] = { 0, 3, 4, 100000000LL, 100000000LL, 100000000LL,
                                        100000000LL, 100000000LL, 10000000LL, 36000000LL, 4102444800LL };
    int i;

    while (n < 12) {
        wchar_t *bar;
        fields[n++] = p;
        bar = wcschr(p, L'|');
        if (bar == NULL) break;
        *bar = L'\0';                            /* 就地切断字段 */
        p = bar + 1;
    }
    if (n != 11) return 0;                       /* 字段数量不符（含竖线等异常） */
    if (!valid_name_w(fields[0])) return 0;

    for (i = 1; i <= 10; ++i) {
        if (!parse_ll(fields[i], minv[i], maxv[i], &v[i])) return 0;
    }
    /* 统计量之间的一致性检查：这些关系在任何一局真实游戏中都必须成立，
       不成立的记录说明文件被改坏或写入出错，直接整行丢弃 */
    if (v[5] + v[6] != v[4]) return 0;           /* 正确数 + 错误数 = 击键数 */
    if (v[7] > v[5]) return 0;                   /* 最高连击不能超过正确数 */
    if (v[8] > v[5]) return 0;                   /* 完成词条数不能超过正确字符数 */
    if (v[4] == 0 && (v[5] != 0 || v[6] != 0 || v[7] != 0)) return 0;

    /* 校验通过后才写出结果，避免调用者拿到“一半新一半旧”的结构体 */
    memset(out, 0, sizeof(*out));
    wcscpy(out->name, fields[0]);
    out->lang = (int)v[1];
    out->level = (int)v[2];
    out->score = (int)v[3];
    out->keystrokes = (int)v[4];
    out->correct = (int)v[5];
    out->errors = (int)v[6];
    out->max_combo = (int)v[7];
    out->items_done = (int)v[8];
    out->elapsed_ms = (int)v[9];
    out->timestamp = (long long)v[10];
    return 1;
}

/* 从成绩文件读取全部记录。
   返回值：0 表示成功（包括“文件不存在”这一正常情况）；-1 表示读取失败。
   通过 skipped 返回被跳过的损坏行数，便于主菜单给出提示。

   读取流程与容错策略：
     1. 先清空链表，保证本次加载的结果是完整、独立的；
     2. 以二进制方式打开（"rb"），避免 Windows 文本模式自动转换换行符，
        从而能精确判断超长行与 BOM；
     3. 逐行读取 → 去掉行尾换行 → 首行去 BOM → 跳过空行与 '#' 注释 →
        UTF-8 转宽字符 → 字段校验 → 建节点挂到链表尾；
     4. 任何单行出错只增加 bad 计数并继续处理下一行，不让一行的错误
        影响其他正常记录；
     5. 只有“内存不足”或“读文件出错”这种全局性故障才返回 -1，
        并清空链表，保持内存状态干净。 */
int records_load(RecordList *list, int *skipped) {
    FILE *fp;
    char line[1024];          /* 按字节读入的原始行 */
    wchar_t wline[1024];      /* 转换成宽字符后的行，供字段解析使用 */
    int first = 1;            /* 是否仍在处理第一行（只有第一行可能有 BOM） */
    int bad = 0;              /* 损坏行计数 */
    int read_err = 0;         /* 是否发生过读错误 */
    RecordNode **tail;        /* 指向“最后一个节点的 next 指针”，用于 O(1) 尾插 */

    if (skipped != NULL) *skipped = 0;
    if (list == NULL) return -1;
    records_clear(list);

    fp = _wfopen(g_file_path, L"rb");
    if (fp == NULL) {
        /* 打开失败要区分两种情况：
           - 文件根本不存在：首次运行，属于正常状态，返回 0；
           - 文件存在但打不开（被占用、无权限）：属于异常，返回 -1。 */
        DWORD attr = GetFileAttributesW(g_file_path);
        if (attr == INVALID_FILE_ATTRIBUTES) {
            DWORD e = GetLastError();
            if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) return 0;
        }
        return -1;                                      /* 文件存在但无法读取，或路径异常 */
    }
    tail = &list->head;                                 /* 初始时“尾指针”就是头指针 */
    while (fgets(line, (int)sizeof(line), fp) != NULL) {
        size_t len = strlen(line);
        Record rec;
        int wlen;

        /* 超长行直接丢弃，避免截断后误解析：
           判断依据是“缓冲区被填满且最后一个字符不是换行符”，
           此时行还没读完，需要把剩余部分读到换行处一起扔掉。 */
        if (len == sizeof(line) - 1 && line[len - 1] != '\n') {
            int c;
            while ((c = fgetc(fp)) != '\n' && c != EOF) { }
            ++bad;
            continue;
        }
        /* 去掉行尾的 \r\n / \n，统一成以 '\0' 结尾的纯内容 */
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        if (first) {
            first = 0;
            /* 某些编辑器会在文件开头写入 UTF-8 BOM（EF BB BF），
               若不剔除，BOM 会被当成姓名的一部分，导致记录被判为损坏。 */
            /* 0xEF 0xBB 0xBF 正是 UTF-8 BOM 的三个字节 */
            if (len >= 3 && (unsigned char)line[0] == 0xEF &&
                (unsigned char)line[1] == 0xBB && (unsigned char)line[2] == 0xBF) {
                memmove(line, line + 3, len - 2);   /* 去除 UTF-8 BOM */
                len -= 3;
            }
        }
        if (len == 0 || line[0] == '#') continue;       /* 跳过空行与注释行 */

        /* 转换时使用 MB_ERR_INVALID_CHARS，遇到非法 UTF-8 字节序列就失败，
           而不是静默替换成问号，从而把真正损坏的行识别出来。 */
        wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, line, -1, wline,
                                   (int)(sizeof(wline) / sizeof(wline[0])));
        if (wlen <= 0) { ++bad; continue; }            /* 非法 UTF-8：跳过该行 */
        if (!parse_record_line(wline, &rec)) { ++bad; continue; }

        /* 校验通过才分配节点：先申请内存，失败则整体回滚 */
        {
            RecordNode *node = (RecordNode *)malloc(sizeof(RecordNode));
            if (node == NULL) {
                fclose(fp);
                records_clear(list);                   /* 读取失败时不得保留不完整的记录 */
                if (skipped != NULL) *skipped = bad;
                return -1;                             /* 内存不足 */
            }
            node->data = rec;
            node->next = NULL;
            *tail = node;                              /* 挂到链表尾部 */
            tail = &node->next;                        /* 尾指针后移，保持 O(1) 插入 */
            list->count++;
        }
    }
    read_err = ferror(fp);
    fclose(fp);
    if (skipped != NULL) *skipped = bad;
    if (read_err) {
        records_clear(list);
        return -1;
    }
    return 0;
}

/* 把整条链表写入成绩文件。
   返回值：0 成功；-1 失败（原因写入 err，供界面提示，可为 NULL）。

   “临时文件 + 整体替换”策略：
     1. 先写 records.tmp，写的过程中原 records.txt 完全不受影响；
     2. 全部写完并 fclose 成功后才用 MoveFileEx 替换正式文件；
     3. 任何一步失败都删除临时文件并返回错误，原文件保持不变。
   这样即使中途断电、磁盘写满，也不会出现“成绩文件被截断”的情况。 */
int records_save(const RecordList *list, wchar_t *err, size_t err_cap) {
    FILE *fp;
    const RecordNode *p;
    wchar_t line[512];
    int failed = 0;

    if (err != NULL && err_cap > 0) err[0] = L'\0';
    if (list == NULL) {
        if (err != NULL && err_cap > 0) swprintf(err, err_cap, L"记录列表为空");
        return -1;
    }
    /* 路径尚未初始化时补做一次，使本函数可以独立调用 */
    if (g_file_path[0] == L'\0' && records_init_path() != 0) {
        if (err != NULL && err_cap > 0) swprintf(err, err_cap, L"数据路径初始化失败");
        return -1;
    }
    if (ensure_data_dir() != 0) {
        if (err != NULL && err_cap > 0)
            swprintf(err, err_cap, L"无法创建数据目录（请检查程序所在目录的写入权限）");
        return -1;
    }
    fp = _wfopen(g_tmp_path, L"wb");
    if (fp == NULL) {
        if (err != NULL && err_cap > 0)
            swprintf(err, err_cap, L"无法创建临时文件（请检查磁盘空间与写入权限）");
        return -1;
    }

    /* 第一行写格式说明（以 '#' 开头，读取时会被忽略），方便人工查看文件 */
    if (write_utf8(fp, L"# typing-game records v1 (UTF-8)\r\n") != 0) failed = 1;
    for (p = list->head; p != NULL && !failed; p = p->next) {
        /* 按固定字段顺序拼成一行；字段之间用 '|' 分隔，姓名中不允许出现 '|' */
        int n = swprintf(line, sizeof(line) / sizeof(line[0]),
                         L"%ls|%d|%d|%d|%d|%d|%d|%d|%d|%d|%lld\r\n",
                         p->data.name, p->data.lang, p->data.level, p->data.score,
                         p->data.keystrokes, p->data.correct, p->data.errors,
                         p->data.max_combo, p->data.items_done, p->data.elapsed_ms,
                         p->data.timestamp);
        if (n < 0) { failed = 1; break; }               /* 格式化失败（缓冲区不足等） */
        if (write_utf8(fp, line) != 0) failed = 1;      /* 编码或写盘失败 */
    }
    if (fclose(fp) != 0) failed = 1;                    /* 关闭时也会暴露写盘错误 */
    if (failed) {
        DeleteFileW(g_tmp_path);                        /* 清理半成品，保留原文件 */
        if (err != NULL && err_cap > 0)
            swprintf(err, err_cap, L"写入成绩文件失败（磁盘空间不足或设备错误）");
        return -1;
    }
    /* 先写临时文件再原子替换，避免写入中断导致原文件损坏 */
    if (!MoveFileExW(g_tmp_path, g_file_path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DWORD e = GetLastError();
        DeleteFileW(g_tmp_path);
        if (err != NULL && err_cap > 0)
            swprintf(err, err_cap, L"无法保存成绩文件（系统错误码 %lu）", (unsigned long)e);
        return -1;
    }
    return 0;
}

/* 追加一条记录到链表尾部，返回新节点（供排行榜高亮“本局”使用）。
   注意记录是整体拷贝进节点的，调用者的 Record 变量可以放心回收。
   姓名末尾强制补 '\0'，防止调用者传入未以 '\0' 结尾的姓名。 */
RecordNode *records_add(RecordList *list, const Record *rec) {
    RecordNode *node, *p;
    if (list == NULL || rec == NULL) return NULL;
    node = (RecordNode *)malloc(sizeof(RecordNode));
    if (node == NULL) return NULL;
    node->data = *rec;
    node->data.name[NAME_BUF_SIZE - 1] = L'\0';
    node->next = NULL;
    if (list->head == NULL) {
        list->head = node;                        /* 空表：新节点即头节点 */
    } else {
        p = list->head;
        while (p->next != NULL) p = p->next;       /* 走到尾节点 */
        p->next = node;
    }
    list->count++;
    return node;
}

/* 释放全部节点并把链表恢复为空表。
   先保存 next 再 free，避免“释放后继续使用”的错误。 */
void records_clear(RecordList *list) {
    RecordNode *p;
    if (list == NULL) return;
    p = list->head;
    while (p != NULL) {
        RecordNode *next = p->next;                /* 先记住下一个节点 */
        free(p);
        p = next;
    }
    list->head = NULL;
    list->count = 0;
}

/* 语义上表示“整个链表不再使用”，实现与 records_clear 相同；
   单独保留一个函数名，便于调用处表达意图（退出时 free，菜单里 clear）。 */
void records_free(RecordList *list) {
    records_clear(list);
}

/* 排行榜比较：得分高者在前；同分时正确率高者在前；再按用时短、时间早。
   返回 -1 表示 a 应排在 b 前面，1 表示相反，0 表示完全等价。

   正确率的比较不用浮点数，而是交叉相乘：
       a.correct / a.keystrokes  ?  b.correct / b.keystrokes
    两边同乘 a.keystrokes × b.keystrokes，化为整数比较，
    既避免除零，也避免浮点误差把本应相同的成绩判成不同。 */
static int cmp_by_score(const Record *a, const Record *b) {
    long long lhs, rhs;
    if (a->score != b->score) return a->score > b->score ? -1 : 1;
    lhs = (a->keystrokes > 0) ? (long long)a->correct * b->keystrokes : 0;
    rhs = (b->keystrokes > 0) ? (long long)b->correct * a->keystrokes : 0;
    if (lhs != rhs) return lhs > rhs ? -1 : 1;
    if (a->elapsed_ms != b->elapsed_ms) return a->elapsed_ms < b->elapsed_ms ? -1 : 1;
    if (a->timestamp != b->timestamp) return a->timestamp < b->timestamp ? -1 : 1;
    return 0;
}

/* 历史记录比较：时间新者在前，同一秒内完成的记录再按得分降序 */
static int cmp_by_time(const Record *a, const Record *b) {
    if (a->timestamp != b->timestamp) return a->timestamp > b->timestamp ? -1 : 1;
    return cmp_by_score(a, b);
}

/* 按当前排序模式判断 a 是否应排在 b 之前（含相等）。
   把“模式选择”集中在这里，归并过程就只需要调用一个函数。 */
static int node_before(const RecordNode *a, const RecordNode *b, RecordSortMode mode) {
    return (mode == SORT_BY_SCORE) ? (cmp_by_score(&a->data, &b->data) <= 0)
                                   : (cmp_by_time(&a->data, &b->data) <= 0);
}

/* 合并两个已排序链表（稳定合并）。
   用栈上的 dummy 节点作为“哑头”，可以省去“第一个节点要单独判断”的分支，
   最后返回 dummy.next 即为合并后的真正头指针。
   使用 <= 判断使相等元素保持原有先后顺序，即稳定排序。 */
static RecordNode *merge_lists(RecordNode *a, RecordNode *b, RecordSortMode mode) {
    RecordNode dummy;
    RecordNode *tail = &dummy;
    dummy.next = NULL;
    while (a != NULL && b != NULL) {
        RecordNode *pick;
        if (node_before(a, b, mode)) {
            pick = a;
            a = a->next;
        } else {
            pick = b;
            b = b->next;
        }
        tail->next = pick;
        tail = pick;
    }
    tail->next = (a != NULL) ? a : b;
    return dummy.next;
}

/* 链表归并排序：O(n log n)，不受记录数量增长影响。
   步骤：
     1. 递归终止条件：空表或只有一个节点时本身有序；
     2. 快慢指针找中点——fast 每次走两步、slow 每次走一步，
        fast 到尾时 slow 正好在中点前一个位置；
     3. 从 slow 处断开成两个子链表，分别递归排序；
     4. 合并两个有序子链表。
   相比“交换节点数据”的冒泡/插入排序，归并排序只改指针，
   记录内容不会被搬动，且链表规模变大后性能优势明显。 */
static RecordNode *merge_sort_nodes(RecordNode *head, RecordSortMode mode) {
    RecordNode *slow, *fast, *mid, *left, *right;
    if (head == NULL || head->next == NULL) return head;
    slow = head;
    fast = head->next;
    while (fast != NULL && fast->next != NULL) {
        slow = slow->next;
        fast = fast->next->next;
    }
    mid = slow->next;
    slow->next = NULL;
    left = merge_sort_nodes(head, mode);
    right = merge_sort_nodes(mid, mode);
    return merge_lists(left, right, mode);
}

/* 对外排序入口。0 或 1 个节点无需排序，直接返回；
   否则用排序结果替换链表头。count 不做改动（节点数量没变）。 */
void records_sort(RecordList *list, RecordSortMode mode) {
    if (list == NULL || list->count <= 1) return;
    list->head = merge_sort_nodes(list->head, mode);
}

/* 计算某节点的名次（1 起）。
   采用“按指针地址查找”而不是“按内容比较”，
   因此即使存在两条完全相同的成绩，也能准确定位到刚插入的那一条。
   调用前链表应已按得分排序；节点不在链表中时返回 0。 */
int records_rank_of(const RecordList *list, const RecordNode *node) {
    const RecordNode *p;
    int rank = 1;
    if (list == NULL || node == NULL) return 0;
    for (p = list->head; p != NULL; p = p->next, ++rank) {
        if (p == node) return rank;
    }
    return 0;
}

/* 正确率（%）= 正确数 / 击键数 × 100。
   击键数为 0（例如未输入任何字符就结束）时返回 0，避免除零。 */
double records_accuracy(const Record *rec) {
    if (rec == NULL || rec->keystrokes <= 0) return 0.0;
    return (double)rec->correct * 100.0 / (double)rec->keystrokes;
}

/* 速度（字符/分钟）= 正确数 / 毫秒 × 60000。
   用“正确字符数”而不是“击键数”统计，更能反映实际有效输入速度。 */
double records_cpm(const Record *rec) {
    if (rec == NULL || rec->elapsed_ms <= 0) return 0.0;
    return (double)rec->correct * 60000.0 / (double)rec->elapsed_ms;
}

/* 把时间戳转换成可读文本。
   时间戳来自 time()，可能因文件被手工修改而为 0 或超出合理范围
   （上限取 2100-01-01），此时统一显示“时间未知”，不显示乱码日期。 */
void records_format_time(long long timestamp, wchar_t *buf, size_t cap, int with_year) {
    time_t t;
    struct tm *lt;
    if (buf == NULL || cap == 0) return;
    buf[0] = L'\0';
    /* 4102444800 是 2100-01-01 00:00:00 UTC 的秒数，用作合理时间戳的上界 */
    if (timestamp <= 0 || timestamp > 4102444800LL) {
        swprintf(buf, cap, L"时间未知");
        return;
    }
    t = (time_t)timestamp;
    lt = localtime(&t);
    if (lt == NULL) {
        swprintf(buf, cap, L"时间未知");
        return;
    }
    if (with_year) {
        swprintf(buf, cap, L"%04d-%02d-%02d %02d:%02d",
                 lt->tm_year + 1900, lt->tm_mon + 1, lt->tm_mday, lt->tm_hour, lt->tm_min);
    } else {
        swprintf(buf, cap, L"%02d-%02d %02d:%02d",
                 lt->tm_mon + 1, lt->tm_mday, lt->tm_hour, lt->tm_min);
    }
}
