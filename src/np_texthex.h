/* np_texthex.h — H5: 文本 ↔ Hex 联动上下文.
 *
 * 文档要求（H5 · S2 · P1 · 复审版蓝图 L296）：
 *  「二进制中的字符串与文本源码互不连通。Hex 选字节→提取可打印串→解释/
 *    翻译；文本选区→定位字节；默认只发选区，字节上限硬约束。」
 * 上下文预算（L105/L848）：二进制默认只发选区字节，硬上限按 16 字节行边界
 * 截断并标注截断位置；全文发送需二次确认。
 *
 * 双向能力：
 *  - HEX→TEXT：给定 hex 选区字节，提取连续可打印串，构造"解释/翻译"上下文
 *    （只含选区摘要+串列表，受字节上限硬约束），内置保守启发式或注入 AI 回调
 *    产出候选解释/翻译；串带绝对偏移可回跳 hex。
 *  - TEXT→HEX：给定文本选区字节，在字节缓冲中定位所有匹配的字节偏移，命中
 *    可回跳 hex；needle 同样受字节上限硬约束，命中数有界。
 *
 * 安全红线 / 诚实边界：
 *  - 只读：消费字节与文本选区，不改任何字节/文件；
 *  - AI 通过<b>注入回调</b>接入（不 spawn/不联网/不硬链 LLM）；
 *  - 默认只发选区；字节上限按 16 字节行边界向下对齐截断，标注 trunc_at；
 *  - 后端输出视为不可信：剥离控制字符、有界截断；
 *  - 所有输出标注<b>候选·待确认</b>与 provenance（来源/任务/发送字节/截断），
 *    默认只读；Text→Hex 按 UTF-8 原样字节匹配，不臆造其他编码解释。
 */
#ifndef NP_TEXTHEX_H
#define NP_TEXTHEX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NP_TH_MAX_CTX       8192    /* 传给 AI 后端的上下文包上限 */
#define NP_TH_MAX_RESULT    8192    /* 解释/翻译输出上限 */
#define NP_TH_MAX_NOTE      240
#define NP_TH_MAX_SOURCE    200
#define NP_TH_MAX_STRINGS   128     /* 提取的可打印串条数上限 */
#define NP_TH_STR_CAP       512     /* 单条可打印串文本上限 */
#define NP_TH_MAX_HITS      256     /* 定位命中上限 */
#define NP_TH_MIN_PRINT     3       /* 可打印串最小长度 */
#define NP_TH_DEFAULT_CAP   4096    /* 默认字节上限（16 的倍数） */

typedef enum { NP_TH_HEX_TO_TEXT = 0, NP_TH_TEXT_TO_HEX = 1 } np_th_dir_t;
const char *np_th_dir_name(np_th_dir_t d);

/* 解释任务（仅 Hex→Text 使用） */
typedef enum { NP_TH_TASK_EXPLAIN = 0, NP_TH_TASK_TRANSLATE = 1 } np_th_task_t;
const char *np_th_task_name(np_th_task_t t);

typedef enum {
    NP_TH_OK = 0,
    NP_TH_ERR_ARG,
    NP_TH_ERR_FULL,         /* 容量不足 */
    NP_TH_ERR_NOSEL,        /* 无有效选区/无可打印串/无命中 */
    NP_TH_ERR_BACKEND       /* 注入 AI 后端失败或输出为空 */
} np_th_status_t;
const char *np_th_status_name(np_th_status_t s);

/* 一条可打印串（Hex→Text 提取结果） */
typedef struct {
    size_t offset;                  /* 相对文件起点的绝对偏移 */
    size_t length;                  /* 字节数 */
    char   text[NP_TH_STR_CAP];     /* 可打印文本（NUL 结尾，有界截断） */
} np_th_string_t;

/* 一个定位命中（Text→Hex 结果） */
typedef struct {
    size_t offset;                  /* 命中起始偏移 */
    size_t length;                  /* 命中字节长度 */
} np_th_hit_t;

/* 联动结果（较大，调用方宜放静态/全局，避免栈溢出） */
typedef struct {
    np_th_dir_t dir;
    np_th_task_t task;
    char     source[NP_TH_MAX_SOURCE];  /* 来源标记（文件名/描述） */
    size_t   sel_off;                   /* 选区起点（绝对偏移） */
    size_t   sel_len;                   /* 选区原始长度 */
    size_t   sent_bytes;                /* 实际分析/发送字节数（截断后） */
    bool     truncated;                 /* 是否因字节上限截断 */
    size_t   trunc_at;                  /* 截断位置（绝对偏移）；未截断为 SIZE_MAX */
    /* Hex→Text */
    np_th_string_t strings[NP_TH_MAX_STRINGS];
    int      nstrings;
    char     explanation[NP_TH_MAX_RESULT];  /* 候选解释/翻译（内置或 AI） */
    /* Text→Hex */
    np_th_hit_t hits[NP_TH_MAX_HITS];
    int      nhits;
    /* provenance / 诚实边界 */
    char     note[NP_TH_MAX_NOTE];
    int      conf;                      /* 0..100 保守置信度 */
    bool     candidate;                 /* 恒 true：候选·待确认 */
    bool     readonly;                  /* 恒 true：默认只读 */
} np_th_result_t;

/* AI 后端回调：给定上下文包（只含选区摘要 + 可打印串 + 任务），把候选
 * 解释/翻译写入 out（有界）。返回 true 成功。后端只在本地运行；本模块
 * 不上传全文、不访问网络、不 spawn。 */
typedef bool (*np_th_interpret_fn)(const char *context,
                                   char *out, size_t cap, void *user);

/* 字节上限硬约束：把选区截断到 cap_hint（<=0 用默认值）并向下对齐到
 * 16 字节行边界。返回实际可用字节数；truncated/trunc_at 输出截断标注。 */
size_t np_th_clamp(size_t sel_off, size_t sel_len, size_t file_len,
                   size_t cap_hint, bool *truncated, size_t *trunc_at);

/* 从 data[sel_off, sel_off+send) 提取连续可打印 ASCII 串（长度>=min_print），
 * 每条记录绝对偏移与文本。返回串数（有界 max）。 */
int np_th_extract_strings(const uint8_t *data, size_t sel_off, size_t send,
                          int min_print, np_th_string_t *out, int max);

/* 构造 Hex→Text 的 AI 上下文包（只读）：来源/选区范围/截断标注/可打印串/
 * 选区 hex 摘要（前 256 字节）+ 候选·待确认要求。返回写入字节数，-1 错。 */
int np_th_build_context_hex2text(const uint8_t *data, size_t sel_off, size_t send,
                                 const np_th_string_t *strings, int nstrings,
                                 bool truncated, size_t trunc_at,
                                 np_th_task_t task, const char *source,
                                 char *out, size_t cap);

/* Hex→Text 内置保守生成：从选区提取可打印串，产出候选解释（不臆造语义，
 * 不调用 AI）。 */
np_th_status_t np_th_hex2text_builtin(const uint8_t *data, size_t sel_off,
                                      size_t sel_len, size_t file_len,
                                      size_t cap_hint, np_th_task_t task,
                                      const char *source, np_th_result_t *out);

/* Hex→Text 注入 AI 生成：调用回调 → 清洗输出 → 候选解释/翻译。 */
np_th_status_t np_th_hex2text_external(const uint8_t *data, size_t sel_off,
                                       size_t sel_len, size_t file_len,
                                       size_t cap_hint, np_th_task_t task,
                                       const char *source,
                                       np_th_interpret_fn fn, void *user,
                                       np_th_result_t *out);

/* Text→Hex 定位：在 data[0,file_len) 中查找 needle 的全部字节偏移（按
 * UTF-8 原样字节），needle 受字节上限硬约束，命中数有界。 */
np_th_status_t np_th_text2hex(const uint8_t *data, size_t file_len,
                              const uint8_t *needle, size_t needle_len,
                              size_t cap_hint, const char *source,
                              np_th_result_t *out);

/* 不可信输出清洗：控制字符/DEL 剥离 + 有界截断。 */
void np_th_sanitize(const char *in, char *out, size_t cap);

/* 渲染 Markdown（provenance、候选标注、串/命中、诚实边界）。 */
int np_th_render(const np_th_result_t *r, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
#endif /* NP_TEXTHEX_H */
