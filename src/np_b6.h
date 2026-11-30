/* np_b6.h — B6: 文本补全升级（多行 + tabstop + 链式接受 + 来源指示）.
 *
 * 文档要求（B6 · S1 · P1）：ghost text 从单行扩展到多行 + tabstop + 链式
 * 接受，补来源指示；沿用 inline_gen / inline_fail_streak / np_openai_chat_ex。
 *
 * 与现有实现的关系（不重复造轮子）：
 *  - 多行数据链路已通：prompt 允许多行、np_inline_clean 保留多行、
 *    CUI ghost 整段存储、Tab 整段接受（vendor/CUI/src/cui_editor.c）。
 *  - 本模块负责 UI 提示所需的**纯模型层**：段/tabstop 解析（与 vendor
 *    Tab 链式接受同语义）、来源指示行、失败退避建议。真正的插入仍由
 *    vendor 编辑器完成，本模块不碰文本缓冲。
 *  - vendor 侧的链式接受在 cui_editor.c 内自包含实现（tabstop 语法
 *    ${n:default} / $n），与本模块解析同语义；两处均为无状态纯函数。
 *
 * 安全红线 / 诚实边界：
 *  - 只读解析，不修改任何文本缓冲、不发起网络请求；
 *  - 来源指示明确标注「AI 生成 · 候选 · 未确认」；
 *  - 退避只是建议值，是否采用由调用方决定；fail_streak 语义保持
 *    「仅提示+退避，不停用」，成功即完全恢复。
 */
#ifndef NP_B6_H
#define NP_B6_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NP_B6_MAX_PREVIEW   256
#define NP_B6_MAX_SOURCE    96
#define NP_B6_MAX_MODEL     96
#define NP_B6_MAX_LINE      256

/* ---------------- 段与 tabstop 解析（与 vendor 链式接受同语义） ---------------- */

/* 补全文本的段数（按 '\n' 分；末段无换行也计 1；空文本 = 0 段）。 */
int np_b6_segment_count(const char *text);

/* 下一段预览（剥离 tabstop 语法后的显示文本，供 UI 工具条提示）。
 * 返回段长度（不含换行）；无段返回 -1。out 可为 NULL（只测长度）。 */
int np_b6_next_preview(const char *text, char *out, size_t cap);

/* 剩余段数（当前段之后还有几段）。 */
int np_b6_remaining(const char *text);

/* 段内是否含 tabstop 标记（${n:...} 或 ${n}；裸 $n 不算，避免误吞 "$5" 等正文）。 */
bool np_b6_has_tabstop(const char *seg);

/* 将 tabstop 语法剥离为插入文本：${1:foo} -> foo，${2} -> ""。
 * 返回剥离后的长度；out 可为 NULL（只测长度）。 */
int np_b6_strip_tabstop(const char *seg, char *out, size_t cap);

/* ---------------- 来源指示（candidate provenance） ---------------- */
typedef struct {
    char backend[NP_B6_MAX_SOURCE];   /* provider 名 / 后端名 */
    char model[NP_B6_MAX_MODEL];      /* 模型名 */
    bool ai_used;                     /* true=AI 生成；false=本地规则 */
} np_b6_source_t;

/* 渲染来源指示行（含「候选·未确认」标注）。
 * 返回写入长度；src 为 NULL 时写占位说明。 */
int np_b6_source_line(const np_b6_source_t *src, char *out, size_t cap);

/* ---------------- 失败退避建议 ----------------
 * streak < 3：返回 base_delay（沿用 inline_delay 现语义）。
 * streak >= 3：base_delay * 2^min(streak-2, 3)，封顶 8 倍。
 * 结果下限 1 秒。 */
int np_b6_backoff_delay(int base_delay, int fail_streak);

#ifdef __cplusplus
}
#endif
#endif /* NP_B6_H */
