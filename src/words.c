/*******************************************************************************
 * 文件：words.c
 * 作用：内置词库、难度参数与随机抽词的实现。
 *
 * 数据组织方式：
 *   英文、中文各有 4 个难度的词表（EN_LV1~4、ZH_LV1~4），全部是静态常量数组，
 *   程序运行期间只读不写，因此不需要动态分配内存，也不会出现越界改写。
 *   再用 EN_LISTS/ZH_LISTS 两个指针数组把“难度 → 词表”的映射集中起来，
 *   上层只需传入 level 就能取到对应词表，不必写一长串 switch。
 *
 * 关于混合模式（LANG_MIX）：
 *   混合模式没有独立的词表，而是把英文表与中文表首尾相接：
 *   下标 0 ~ 英文条数-1 对应英文词条，之后的区间对应中文词条。
 *   这样 words_count / words_get 可以用同一套下标逻辑处理三种语言。
 ******************************************************************************/

#include "words.h"

#include <stdlib.h>
#include <string.h>

/* ========== 内置词库（所有词条均不含空格，空格键保留为暂停键） ========== */

/*** 英文·入门：简短小写单词 ***/
static const wchar_t *const EN_LV1[] = {
    L"cat", L"dog", L"sun", L"run", L"red", L"box", L"key", L"map", L"cup", L"pen",
    L"hat", L"bus", L"egg", L"fish", L"bird", L"book", L"tree", L"rain", L"wind", L"star",
    L"moon", L"cake", L"milk", L"hand", L"door", L"gold", L"jump", L"kite", L"lion", L"note",
    L"open", L"park", L"quiz", L"rose", L"ship", L"time", L"unit", L"view", L"warm", L"zero"
};
/*** 英文·进阶：首字母大写与常见单词 ***/
static const wchar_t *const EN_LV2[] = {
    L"Hello", L"World", L"China", L"Apple", L"Happy", L"Music", L"Water", L"Tiger", L"Green", L"Smile",
    L"Cloud", L"Dream", L"Focus", L"Light", L"Ocean", L"Panda", L"Quiet", L"River", L"Sweet", L"Train",
    L"Unity", L"Value", L"Whale", L"Youth", L"Zebra", L"Bright", L"Flower", L"Garden", L"Planet", L"Summer",
    L"Winter", L"Coffee", L"Python", L"Orange", L"Silver", L"Memory", L"Future", L"Friend", L"School", L"Window"
};
/*** 英文·高手：数字与符号混合 ***/
static const wchar_t *const EN_LV3[] = {
    L"C++", L"C#", L"grade-A", L"user_01", L"2026", L"100%", L"A*B=C", L"x+y=z", L"hello!", L"v1.0",
    L"key:value", L"a/b/c", L"no.1", L"3.14", L"high-5", L"U.S.A", L"abc123", L"Test_2", L"max&min", L"if(x>0)",
    L"sum=0", L"e=mc2", L"Hi,Tom", L"50%off", L"I'mOK", L"a-b_c", L"www.abc", L"root#1", L"pack@2", L"~wave~",
    L"mail@me", L"Q&A", L"x<y", L"nil;end", L"{key}", L"[ok]", L"1+2=3", L"C:disk", L"a|b", L"k=9;"
};
/*** 英文·大师：较长的代码风格字符串 ***/
static const wchar_t *const EN_LV4[] = {
    L"intmain()", L"for(i=0;i<9;i++)", L"printf(x);", L"if(a!=b){a++;}", L"while(1)loop",
    L"return0;", L"Hello,World!", L"C:/Temp/a.txt", L"https://a.cn", L"user@mail.com",
    L"x=2*y+3;", L"max(3,7)=7", L"a<=b&&c>d", L"s[i]='A';", L"3.14159",
    L"#include", L"score:100%", L"ping->pong", L"a=b?c:d;", L"key=value",
    L"do{work();}", L"0x1F+0b10", L"type$fast!", L"C&C++2026", L"line_1|line_2",
    L"a_b-c.d", L"p%q=10", L"Hi~there!", L"3^2=9", L"n!=0?",
    L"arr[10]={0};", L"if(x>=y)z++;", L"https://t.cn", L"dev@test.io", L"Ctrl+C!",
    L"2019-2026"
};

/*** 中文·入门：常用两字词语 ***/
static const wchar_t *const ZH_LV1[] = {
    L"电脑", L"键盘", L"屏幕", L"汉字", L"程序", L"学习", L"朋友", L"快乐", L"生活", L"春天",
    L"阳光", L"音乐", L"时间", L"梦想", L"努力", L"成功", L"简单", L"认真", L"打字", L"游戏",
    L"网络", L"软件", L"数据", L"文件", L"记忆", L"期待", L"温暖", L"清晨", L"微风", L"星空",
    L"书本", L"校园", L"老师", L"同学", L"家乡", L"幸福", L"勇敢", L"诚实", L"细心", L"健康"
};
/*** 中文·进阶：四字成语 ***/
static const wchar_t *const ZH_LV2[] = {
    L"一心一意", L"全力以赴", L"学以致用", L"熟能生巧", L"精益求精", L"坚持不懈", L"持之以恒", L"专心致志", L"循序渐进", L"温故知新",
    L"举一反三", L"脚踏实地", L"勇往直前", L"迎难而上", L"集思广益", L"一丝不苟", L"日积月累", L"厚积薄发", L"志同道合", L"海阔天空",
    L"春风化雨", L"桃李芬芳", L"生机勃勃", L"繁荣昌盛", L"国泰民安", L"山清水秀", L"鸟语花香", L"心旷神怡", L"井然有序", L"恰到好处",
    L"水到渠成", L"天道酬勤", L"勤能补拙", L"静水流深", L"厚德载物", L"自强不息"
};
/*** 中文·高手：诗词名句（含少量标点） ***/
static const wchar_t *const ZH_LV3[] = {
    L"千里之行始于足下", L"不积跬步无以至千里", L"书山有路勤为径", L"学海无涯苦作舟",
    L"宝剑锋从磨砺出", L"梅花香自苦寒来", L"海内存知己", L"天涯若比邻",
    L"长风破浪会有时", L"直挂云帆济沧海", L"会当凌绝顶", L"一览众山小",
    L"欲穷千里目", L"更上一层楼", L"春眠不觉晓", L"处处闻啼鸟",
    L"白日依山尽", L"黄河入海流", L"读万卷书行万里路", L"纸上得来终觉浅",
    L"绝知此事要躬行", L"问渠那得清如许", L"为有源头活水来", L"沉舟侧畔千帆过",
    L"病树前头万木春", L"学而不思则罔，思而不学则殆。", L"敏而好学，不耻下问。", L"千里之行，始于足下。"
};
/*** 中文·大师：带标点的名篇长句 ***/
static const wchar_t *const ZH_LV4[] = {
    L"天行健，君子以自强不息。", L"地势坤，君子以厚德载物。",
    L"少年易老学难成，一寸光阴不可轻。", L"黑发不知勤学早，白首方悔读书迟。",
    L"山重水复疑无路，柳暗花明又一村。", L"沉舟侧畔千帆过，病树前头万木春。",
    L"宝剑锋从磨砺出，梅花香自苦寒来。", L"长风破浪会有时，直挂云帆济沧海。",
    L"问渠那得清如许？为有源头活水来。", L"纸上得来终觉浅，绝知此事要躬行。",
    L"读书破万卷，下笔如有神。", L"海内存知己，天涯若比邻。",
    L"会当凌绝顶，一览众山小。", L"欲穷千里目，更上一层楼。",
    L"千里之行，始于足下。", L"敏而好学，不耻下问。",
    L"己所不欲，勿施于人。", L"一年之计在于春，一日之计在于晨。",
    L"读万卷书，行万里路。", L"世上无难事，只怕有心人。",
    L"只要功夫深，铁杵磨成针。", L"春风得意马蹄疾，一日看尽长安花。",
    L"业精于勤荒于嬉，行成于思毁于随。", L"长江后浪推前浪，世上新人换旧人。",
    L"落红不是无情物，化作春泥更护花。", L"山高自有客行路，水深自有渡船人。",
    L"书山有路勤为径，学海无涯苦作舟。", L"要知天下事，须读古人书。"
};

/* 求静态数组元素个数。用 sizeof(整体)/sizeof(元素) 计算，
   数组增删词条后无需手工修改数量，避免“数量与实际不一致”的错误。 */
#define ARRAY_LEN(a) ((int)(sizeof(a) / sizeof((a)[0])))

/* 下面四张表把“难度下标 (level-1)”映射到“词表指针”和“词条数量”。
   指针表的类型是“指向 const 指针数组的 const 指针”，保证运行期不会被改写。 */

static const wchar_t *const *const EN_LISTS[LEVEL_COUNT] = { EN_LV1, EN_LV2, EN_LV3, EN_LV4 };
static const int EN_COUNTS[LEVEL_COUNT] = {
    ARRAY_LEN(EN_LV1), ARRAY_LEN(EN_LV2), ARRAY_LEN(EN_LV3), ARRAY_LEN(EN_LV4)
};
static const wchar_t *const *const ZH_LISTS[LEVEL_COUNT] = { ZH_LV1, ZH_LV2, ZH_LV3, ZH_LV4 };
static const int ZH_COUNTS[LEVEL_COUNT] = {
    ARRAY_LEN(ZH_LV1), ARRAY_LEN(ZH_LV2), ARRAY_LEN(ZH_LV3), ARRAY_LEN(ZH_LV4)
};

/* 四级难度配置：
   - seconds   逐级缩短（60 → 25 秒），逼出更快的输入速度；
   - score_mul 逐级提高（100 → 200，即 ×1.0 → ×2.0），高难度得分更可观；
   - 其余两项只用于界面展示，不参与计算。 */
static const LevelInfo LEVELS[LEVEL_COUNT] = {
    { L"入门", 60, 100, L"★☆☆☆", L"短单词 / 常用词语，轻松熟悉键盘" },
    { L"进阶", 45, 120, L"★★☆☆", L"大小写混合 / 四字成语，稳步提速" },
    { L"高手", 35, 150, L"★★★☆", L"数字与符号 / 诗词名句，眼疾手快" },
    { L"大师", 25, 200, L"★★★★", L"综合长串 / 名篇长句，极限冲刺" }
};

/* 内部辅助函数：判断难度是否在合法范围 1~LEVEL_COUNT 内。
   所有对外函数都先做这一层检查，避免用非法下标访问静态数组。 */
static int valid_level(int level) {
    return level >= 1 && level <= LEVEL_COUNT;
}

/* 取难度配置。对外接口按“1 起”编号，而数组下标从 0 开始，
   因此统一做 level - 1 的转换；非法等级返回 NULL 由调用者判断。 */
const LevelInfo *words_level_info(int level) {
    if (!valid_level(level)) return NULL;
    return &LEVELS[level - 1];
}

/* 取语言名称。返回静态字符串常量，调用者只读不释放；
   default 分支保证即使传入非法枚举值也不会返回野指针。 */
const wchar_t *words_lang_name(LangId lang) {
    switch (lang) {
        case LANG_EN:  return L"英文";
        case LANG_ZH:  return L"中文";
        case LANG_MIX: return L"中英混合";
        default:       return L"未知";
    }
}

/* 取语言说明文字，用于语言选择界面的下方提示 */
const wchar_t *words_lang_desc(LangId lang) {
    switch (lang) {
        case LANG_EN:  return L"输入英文单词与符号，适合练习盲打";
        case LANG_ZH:  return L"输入中文词语与名句，需使用中文输入法";
        case LANG_MIX: return L"英文与中文词条随机出现，综合挑战";
        default:       return L"";
    }
}

/* 统计词条数量。混合模式把英文与中文的数量相加，
   与 words_get 中“先英文后中文”的拼接顺序保持一致。 */
int words_count(LangId lang, int level) {
    if (!valid_level(level)) return 0;
    switch (lang) {
        case LANG_EN:  return EN_COUNTS[level - 1];
        case LANG_ZH:  return ZH_COUNTS[level - 1];
        case LANG_MIX: return EN_COUNTS[level - 1] + ZH_COUNTS[level - 1];
        default:       return 0;
    }
}

/* 按下标取词条。
   英文/中文：直接查对应表，下标越界返回 NULL。
   混合模式：先看下标是否落在英文区间，否则减去英文条数后查中文表。 */
const wchar_t *words_get(LangId lang, int level, int index) {
    int cnt;
    if (!valid_level(level) || index < 0) return NULL;
    if (lang == LANG_EN) {
        cnt = EN_COUNTS[level - 1];
        return index < cnt ? EN_LISTS[level - 1][index] : NULL;
    }
    if (lang == LANG_ZH) {
        cnt = ZH_COUNTS[level - 1];
        return index < cnt ? ZH_LISTS[level - 1][index] : NULL;
    }
    if (lang == LANG_MIX) {
        cnt = EN_COUNTS[level - 1];
        if (index < cnt) return EN_LISTS[level - 1][index];
        index -= cnt;
        cnt = ZH_COUNTS[level - 1];
        return index < cnt ? ZH_LISTS[level - 1][index] : NULL;
    }
    return NULL;
}

/* 设置随机数种子。程序只在启动时调用一次，
   种子由“当前秒数 ^ 开机毫秒数 ^ 进程号”混合而成，避免同一秒内多次启动得到相同序列。 */
void words_seed(unsigned int seed) {
    srand(seed);
}

/* 随机抽取一条词条。
   实现要点：
     1. 混合模式先随机决定本次抽英文还是中文，再在对应表内抽取，
        这样中英文出现的概率各占一半，不会被词条数量差异影响；
     2. 用 rand() % cnt 得到合法下标，rand() 非负、cnt > 0，不会越界；
     3. avoid 用于避免与上一词条重复，连续抽到相同词时最多重试 12 次，
        达到上限后直接返回最后一次结果，保证函数一定能在常数时间内结束。 */
const wchar_t *words_pick(LangId lang, int level, const wchar_t *avoid) {
    LangId actual = lang;
    const wchar_t *chosen = NULL;
    int tries;
    if (!valid_level(level)) return NULL;
    if (lang == LANG_MIX) actual = (rand() & 1) ? LANG_EN : LANG_ZH;  /* 随机选一种语言 */
    if (actual != LANG_EN && actual != LANG_ZH) return NULL;
    for (tries = 0; tries < 12; ++tries) {
        int cnt = (actual == LANG_EN) ? EN_COUNTS[level - 1] : ZH_COUNTS[level - 1];
        int idx;
        if (cnt <= 0) return NULL;                                    /* 空词表保护 */
        idx = rand() % cnt;
        chosen = (actual == LANG_EN) ? EN_LISTS[level - 1][idx] : ZH_LISTS[level - 1][idx];
        if (avoid == NULL || wcscmp(chosen, avoid) != 0) break;       /* 与上一词不同则采用 */
    }
    return chosen;
}
