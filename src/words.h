/*******************************************************************************
 * 文件：words.h
 * 作用：内置词库与难度参数的接口声明。
 *
 * 说明：
 *   词库以“静态二维表”的形式保存在 words.c 中：语言（英文/中文/混合）×
 *   难度（1~4 级）各对应一张词表。等级既决定词条长度与难度，也决定限时和
 *   得分倍率。所有词条都不含空格，以便把空格键留给“暂停”。
 ******************************************************************************/

#ifndef WORDS_H
#define WORDS_H

#include <wchar.h>

/* 语言模式枚举。取 1/2/3 是为了与成绩文件中的整数字段一一对应，
   读写成绩时可以直接存取，无需额外转换。 */
typedef enum {
    LANG_EN = 1,   /* 纯英文：单词、数字与符号 */
    LANG_ZH = 2,   /* 纯中文：词语、成语、诗词 */
    LANG_MIX = 3   /* 中英混合：抽词时随机选择一种语言 */
} LangId;

/* 难度级数：入门 / 进阶 / 高手 / 大师 */
#define LEVEL_COUNT 4

/* 单级难度的全部配置，集中放在 words.c 的 LEVELS 表里 */
typedef struct {
    const wchar_t *name;      /* 难度名称，如“入门”“大师” */
    int seconds;              /* 单局限时（秒），越难时间越短 */
    int score_mul;            /* 得分倍率，以百分比表示：100 = ×1.0，200 = ×2.0 */
    const wchar_t *stars;     /* 星级示意，用于界面展示，如“★★☆☆” */
    const wchar_t *tagline;   /* 词库特点的一句话说明 */
} LevelInfo;

/* 取某级难度的配置。level 取 1~LEVEL_COUNT，非法时返回 NULL。
   返回的是指向静态常量的指针，调用者不需要（也不能）释放。 */
const LevelInfo *words_level_info(int level);

/* 取语言的显示名称（中文/英文/中英混合），非法值返回“未知” */
const wchar_t *words_lang_name(LangId lang);

/* 取语言的一句话说明，用于语言选择界面 */
const wchar_t *words_lang_desc(LangId lang);

/* 统计某语言在某难度下的词条数量；参数非法或数量为 0 时返回 0。
   中英混合模式的返回值等于英文与中文词条数之和。 */
int  words_count(LangId lang, int level);

/* 按下标取词条（0 起）。混合模式下前一半是英文词条、后一半是中文词条，
   越界或参数非法时返回 NULL。 */
const wchar_t *words_get(LangId lang, int level, int index);

/* 随机抽取一条词条。avoid 不为 NULL 时尽量避免抽到与它相同的词条，
   防止连续出现同一个词（最多重试 12 次，抽不到相同即返回）。 */
const wchar_t *words_pick(LangId lang, int level, const wchar_t *avoid);

/* 设置随机数种子。main 中会混入时间、开机毫秒数和进程号，
   使每次运行抽到的词条序列不同。 */
void words_seed(unsigned int seed);

#endif /* WORDS_H */
