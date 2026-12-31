/*******************************************************************************
 * 文件：views.h
 * 作用：各功能页面的接口声明（排行榜、历史记录、词库预览、帮助、通用提示）。
 *
 * 说明：
 *   views 模块只负责“把已有数据画出来”和“与用户做简单交互”，
 *   不修改成绩数据（唯一的例外是用户确认后的清空操作）。
 *   所有函数内部都自己完成绘制 → 等待按键 → 返回的完整流程，
 *   因此 main 中只需一行调用即可。
 ******************************************************************************/

#ifndef VIEWS_H
#define VIEWS_H

#include "records.h"

/* 通用确认对话框：显示标题与问题，返回 1 表示用户确认，0 表示取消（含按 Esc） */
int  views_confirm(const wchar_t *title, const wchar_t *question);

/* 通用提示框：显示两行说明文字，等待用户按任意键关闭。
   line2 可以为 NULL。用于“读取失败”“已清空”等一次性消息。 */
void views_notice(const wchar_t *title, const wchar_t *line1, const wchar_t *line2);

/* 排行榜页面：可先用 ←/→ 切换难度筛选，显示前 10 名。
   highlight 不为 NULL 时，对应记录会高亮并标注“本局”，用于刚结束一局后的展示。 */
void views_leaderboard(const RecordList *records, const RecordNode *highlight);

/* 历史记录页面：输入姓名关键字做模糊查询，结果按时间倒序显示；
   关键字为空时显示全部记录。 */
void views_history(const RecordList *records);

/* 词库预览页面：用数字键切换难度，浏览该难度下的全部中英文词条 */
void views_wordbook(void);

/* 帮助页面：分两页说明操作方式、计分规则、评级标准与文件位置 */
void views_help(void);

/* 清空成绩：二次确认后先尝试把空记录写入文件，成功才清除内存中的链表，
   从而保证内存与文件状态一致。 */
void views_clear_records(RecordList *records);

#endif /* VIEWS_H */
