/* np_btgen.h — H6: AI 生成二进制模板与结构树.
 *
 * 文档要求（H6 · S2 · P0 · 复审版蓝图 L297）：
 *  「自然语言/样例→字段模板 DSL；解析为结构树，点击字段高亮字节区间；
 *    需 C99 解析器；默认只读」。看字节只能靠外部格式文档，无法结构化理解。
 *
 * 边界：C99 模板解析器与结构树已由 np_bt.c 提供（010 Editor Binary
 * Template 子集）。本模块只补「生成半边」——把自然语言描述或样例字节
 * 变成合法的 np_bt DSL 脚本，并交给 np_bt_validate 做语法门禁。
 *
 * 安全红线 / 诚实边界：
 *  - <b>只读</b>：消费样例字节/文本描述，不改任何字节/文件；
 *  - AI 生成通过<b>注入回调</b>接入（不 spawn/不联网/不硬链 LLM）；
 *  - 后端输出视为<b>不可信输入</b>：剥离控制字符、有界截断、magic 形态
 *    校验；生成的模板必须通过 np_bt_validate 才交付，否则拒绝；
 *  - 所有输出标注<b>候选·待确认</b>与 provenance（来源/生成方式/端序），
 *    默认只读；不声称模板正确解释了该格式；
 *  - 内置启发式生成器只做<b>保守字段推断</b>（可打印串/对齐整数/零填充/
 *    端序），不臆造结构，置信度如实标注。
 */
#ifndef NP_BTGEN_H
#define NP_BTGEN_H

#include "np_bt.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NP_BG_MAX_TEMPLATE  12288   /* 模板 DSL 文本上限 */
#define NP_BG_MAX_PROMPT    4096    /* 自然语言描述上限 */
#define NP_BG_MAX_CTX       8192    /* 传给 AI 后端的上下文包上限 */
#define NP_BG_MAX_RENDER    8192
#define NP_BG_MAX_SOURCE    200
#define NP_BG_MAX_NOTE      240
#define NP_BG_MAX_FIELDS    256     /* 推断出的字段数上限 */

typedef enum {
    NP_BG_OK = 0,
    NP_BG_ERR_ARG,
    NP_BG_ERR_FULL,
    NP_BG_ERR_BACKEND,      /* 注入后端失败/输出为空 */
    NP_BG_ERR_SYNTAX        /* 生成的模板未通过 np_bt_validate */
} np_bg_status_t;
const char *np_bg_status_name(np_bg_status_t s);

/* 生成方式 */
typedef enum {
    NP_BG_BUILTIN = 0,      /* 样例字节内置的保守启发式 */
    NP_BG_EXTERNAL          /* 注入式 AI 后端（自然语言/样例） */
} np_bg_source_t;
const char *np_bg_source_name(np_bg_source_t s);

/* 端序推断（保守，仅作模板声明） */
typedef enum {
    NP_BG_LITTLE = 0,
    NP_BG_BIG,
    NP_BG_UNKNOWN
} np_bg_endian_t;
const char *np_bg_endian_name(np_bg_endian_t e);

/* 生成结果 */
typedef struct {
    np_bg_source_t source;
    np_bg_endian_t endian;
    char     source_name[NP_BG_MAX_SOURCE]; /* 来源标记（文件名/描述） */
    char     template[NP_BG_MAX_TEMPLATE];  /* 生成的 np_bt DSL（含 provenance 头） */
    char     note[NP_BG_MAX_NOTE];          /* 诚实说明/已知局限 */
    int      conf;                          /* 0..100 保守置信度 */
    bool     candidate;                     /* 恒 true：候选·待确认 */
    bool     readonly;                      /* 恒 true：默认只读 */
    int      ninferred;                     /* 内置推断的字段数（AI 后端为 0） */
} np_bg_result_t;

/* AI 后端回调：给定上下文包（自然语言描述 + 样例 hex 摘要 + 目标 DSL 语法
 * 提示），把 np_bt DSL 模板写入 out（有界）。返回 true 成功。后端只在本地
 * 运行；本模块不上传原始二进制（只给有界 hex 摘要）、不访问网络。 */
typedef bool (*np_bg_generate_fn)(const char *context,
                                  char *out, size_t cap, void *user);

/* 构造给 AI 的上下文包（只读）：来源、描述、样例 hex 摘要（有界）、
 * np_bt DSL 语法要点与「候选·待确认/默认只读」要求。返回写入字节数，-1 错。 */
int np_bg_build_context(const uint8_t *data, size_t size,
                        const char *prompt, const char *source,
                        char *out, size_t cap);

/* 内置启发式生成：从样例字节保守推断字段序列，产出 np_bt DSL。
 * 只处理前 max_fields 个字段（<= NP_BG_MAX_FIELDS），不臆造结构。 */
np_bg_status_t np_bg_generate_builtin(const uint8_t *data, size_t size,
                                      const char *source, int max_fields,
                                      np_bg_result_t *out);

/* 注入 AI 后端生成：调用回调 → 清洗输出 → 加 provenance 头 →
 * np_bt_validate 语法门禁。失败/语法不合法时返回相应错误。 */
np_bg_status_t np_bg_generate_external(const uint8_t *data, size_t size,
                                       const char *prompt, const char *source,
                                       np_bg_generate_fn fn, void *user,
                                       np_bg_result_t *out);

/* 不可信输出清洗：控制字符/DEL 剥离 + 有界截断（复用 H6 自有实现）。 */
void np_bg_sanitize(const char *in, char *out, size_t cap);

/* 把模板解析为结构树（薄封装 np_bt_execute 在真实样例上执行）。
 * 调用方负责 np_bt_result_free。返回与 np_bt_execute 一致。 */
bool np_bg_parse_tree(const char *template_text,
                      const uint8_t *data, size_t size,
                      np_bt_result *out);

/* 渲染 Markdown（provenance、候选标注、字段数、诚实边界）。 */
int np_bg_render(const np_bg_result_t *r, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
#endif /* NP_BTGEN_H */
