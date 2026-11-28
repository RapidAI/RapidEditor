/* np_dc8.h — DC8: 候选源码审查与生命周期.
 *
 * 文档要求（DC8 · S2 · P1）：反编译结果难与人工分析协同，也容易被误当成
 * 真实源码。候选源码以「生成文档」打开，默认只读并带 provenance；
 * cui_diff_view 逐函数确认；显式「另存为源码」才进入文本轨；
 * 回写二进制必须新建 Patch Job。
 *
 * 安全红线：
 *  - 审查会话<b>只读</b>：消费 DC2 候选源码，不改任何字节/文件；
 *  - 逐函数确认/拒绝：每个函数独立状态 + 审查者 NOTE，全部确认才可
 *    「另存为源码」（fail-closed：未确认/已拒绝一律不得 promote）；
 *  - 生命周期状态机：GENERATED → REVIEWING → CONFIRMED → PROMOTED；
 *    每一步都记审计事件（注入时钟 + provenance）；
 *  - <b>回写二进制必须新建 A3 Patch Job</b>：本模块不提供任何直接写字节
 *    的 API，写回请求一律返回 NP_DC8_ERR_PATCH_JOB_REQUIRED 并记拦截审计；
 *  - provenance 完整保留：来源、语言、生成方式（内置/AI）、DC5 状态、
 *    base_revision。
 *
 * 诚实边界：未确认候选不得进入文本轨；DC5 未验证的候选只能标「未验证
 * 候选」，不得声称等价；本模块不执行 diff、不写文件、不 spawn、不硬链
 * 任何后端——diff 由 UI 的 cui_diff_view 呈现，另存由 UI 显式触发。
 */
#ifndef NP_DC8_H
#define NP_DC8_H

#include "np_dc2.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NP_DC8_MAX_FUNCS   32
#define NP_DC8_MAX_NOTE    200
#define NP_DC8_MAX_LEVEL   32
#define NP_DC8_MAX_EVENTS  128
#define NP_DC8_MAX_OUT     32768

typedef enum {
    NP_DC8_OK = 0,
    NP_DC8_ERR_ARG,
    NP_DC8_ERR_FULL,
    NP_DC8_ERR_STATE,                /* 状态机不允许该操作（如 promote 后 mark） */
    NP_DC8_ERR_NOT_CONFIRMED,        /* 有函数未确认/被拒绝，不得 promote */
    NP_DC8_ERR_DUP,                  /* 重复函数名 */
    NP_DC8_ERR_PATCH_JOB_REQUIRED    /* 回写二进制必须新建 Patch Job（非错误数据） */
} np_dc8_status_t;
const char *np_dc8_status_name(np_dc8_status_t s);

/* 逐函数审查状态 */
typedef enum {
    NP_DC8_PENDING = 0,
    NP_DC8_CONFIRMED,
    NP_DC8_REJECTED
} np_dc8_review_state_t;
const char *np_dc8_review_state_name(np_dc8_review_state_t s);

/* 会话生命周期状态机 */
typedef enum {
    NP_DC8_DOC_GENERATED = 0,   /* 生成文档（默认只读） */
    NP_DC8_DOC_REVIEWING,       /* 审查中（至少一次确认/拒绝） */
    NP_DC8_DOC_CONFIRMED,       /* 全部确认，待另存 */
    NP_DC8_DOC_PROMOTED         /* 已显式另存为源码，进入文本轨 */
} np_dc8_doc_state_t;
const char *np_dc8_doc_state_name(np_dc8_doc_state_t s);

/* 审计事件类型 */
typedef enum {
    NP_DC8_EV_INIT = 0,
    NP_DC8_EV_ADD,
    NP_DC8_EV_CONFIRM,
    NP_DC8_EV_REJECT,
    NP_DC8_EV_PROMOTE,
    NP_DC8_EV_WRITE_BLOCKED
} np_dc8_event_t;
const char *np_dc8_event_name(np_dc8_event_t e);

/* 注入时钟（NULL 时用 "unknown"），与 X12 风格一致 */
typedef void (*np_dc8_clock_fn)(char *buf, size_t cap, void *user);

/* 一个候选函数的审查记录（含 provenance 与源码副本） */
typedef struct {
    char                 func_name[NP_DC2_MAX_NAME];
    uint64_t             func_addr;
    np_dc2_lang_t        lang;
    bool                 from_ai;        /* true=注入 AI 后端，false=内置模板 */
    bool                 dc5_verified;   /* DC5 是否给出等价结论 */
    char                 dc5_level[NP_DC8_MAX_LEVEL]; /* V0..V3 / 未验证候选 */
    uint64_t             base_revision;  /* 源二进制 base_revision（供 Patch Job） */
    np_dc8_review_state_t state;
    char                 note[NP_DC8_MAX_NOTE];
    char                 code[NP_DC2_MAX_CODE]; /* 候选源码全文（含 provenance 头） */
} np_dc8_candidate_t;

/* 审计事件 */
typedef struct {
    np_dc8_event_t kind;
    char           timestamp[40];
    char           detail[NP_DC8_MAX_NOTE];
} np_dc8_audit_t;

/* 审查会话 */
typedef struct {
    char               source[NP_DC2_MAX_SOURCE]; /* 来源二进制/协议文件名 */
    np_dc8_doc_state_t doc_state;
    bool               readonly;        /* PROMOTED 前恒 true */
    int                ncands;
    np_dc8_candidate_t cands[NP_DC8_MAX_FUNCS];
    int                nevents;
    np_dc8_audit_t     events[NP_DC8_MAX_EVENTS];
} np_dc8_session_t;

/* 初始化空会话（生成文档，只读）。source 为来源标记。 */
void np_dc8_init(np_dc8_session_t *s, const char *source,
                 np_dc8_clock_fn clock, void *user);

/* 加入一个 DC2 候选函数（含 provenance）。重复 func_name 拒绝。
 * dc5_verified=false 时 dc5_level 强制为「未验证候选」。 */
np_dc8_status_t np_dc8_add_candidate(np_dc8_session_t *s,
                                     const np_dc2_result_t *dc2,
                                     bool dc5_verified, const char *dc5_level,
                                     uint64_t base_revision,
                                     np_dc8_clock_fn clock, void *user);

/* 逐函数确认/拒绝（仅 REVIEWING/CONFIRMED/GENERATED 状态允许）。
 * 任一函数被拒绝后会话不再是 CONFIRMED；全部确认自动置 CONFIRMED。 */
np_dc8_status_t np_dc8_mark(np_dc8_session_t *s, const char *func_name,
                            np_dc8_review_state_t state, const char *note,
                            np_dc8_clock_fn clock, void *user);

/* 是否全部候选均已确认（ncands>0 且无 PENDING/REJECTED）。 */
bool np_dc8_all_confirmed(const np_dc8_session_t *s);

/* 已确认数量 / 按函数名查候选（不存在返回 NULL）。 */
int np_dc8_confirmed_count(const np_dc8_session_t *s);
const np_dc8_candidate_t *np_dc8_candidate(const np_dc8_session_t *s,
                                           const char *func_name);

/* 显式「另存为源码」：仅全部确认且尚未 PROMOTED 时允许。
 * 把所有候选源码（保留 provenance 头）拼接到 text_out（文本轨内容），
 * 置 PROMOTED、readonly=false，记审计事件。 */
np_dc8_status_t np_dc8_promote(np_dc8_session_t *s,
                               char *text_out, size_t cap,
                               np_dc8_clock_fn clock, void *user);

/* 回写二进制请求：一律拒绝并写引导文案到 guidance（建议新建 A3 Patch
 * Job：base_revision 与三轨 hunk），记拦截审计。永远返回
 * NP_DC8_ERR_PATCH_JOB_REQUIRED。本模块无直接写字节路径。 */
np_dc8_status_t np_dc8_request_binary_write(np_dc8_session_t *s,
                                            size_t offset,
                                            char *guidance, size_t cap,
                                            np_dc8_clock_fn clock, void *user);

/* 渲染 Markdown 审查报告（provenance、逐函数状态、生命周期、审计日志、
 * 诚实边界）。返回写入字节数，-1 表示参数/容量不足。 */
int np_dc8_render(const np_dc8_session_t *s, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
#endif /* NP_DC8_H */
