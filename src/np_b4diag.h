/* np_b4diag.h — B4: 诊断 → 修复闭环（诊断聚合层 · 候选·只读）.
 *
 * 文档要求（B4 · S1 · P0 · 复审版蓝图）：
 *  「编译错误、语法错误、搜索结果分散，修完还要手动回到出错点；
 *    cui_problems 聚合；已有 ai_extra + LaTeX 编译日志修复先例，扩展到
 *    多来源诊断的聚合 + AI 定位 + 修复候选 + 回跳出错点」。
 *
 * 与现有模块的关系（不重复造轮子）：
 *  - vendor/CUI 已提供 cui_problems_ex / cui_diagnostic 面板组件（零接线）；
 *    本模块只产出结构化诊断，UI 层转换为 cui_diagnostic 即可，不自带 UI。
 *  - np_ai_fix_compile（LaTeX 编译日志 → ai_extra → Diff 修复）是先例；
 *    本模块把「整段日志原样喂 AI」升级为「解析成结构化诊断 + 带位置的
 *    修复候选」，修复写回仍由现有 ai_apply / 补丁审查链路负责。
 *  - np_patch / np_review 是写回协议；本模块只读、绝不自动改文件。
 *
 * 安全红线 / 诚实边界：
 *  - 候选·只读：不下载、不联网、不 spawn、不改任何文件；
 *  - AI 定位/修复经注入回调提供（UI 应以剪贴板回填实现）；
 *  - fail-closed：无输入 / 容量满 / AI 回填格式非法或索引越界时明确拒绝，
 *    不静默伪造诊断、不假装已修复；
 *  - provenance 完整：来源标记、去重数、无位置数、AI 是否参与、拒绝数；
 *  - 每条诊断与修复候选恒 candidate=true，必须人工确认后才写入；
 *  - 位置解析带 endptr 校验，非法行号/列号一律判为无位置（不静默为 0）。
 */
#ifndef NP_B4DIAG_H
#define NP_B4DIAG_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NP_B4_MAX_PROBLEMS  128
#define NP_B4_MAX_FILE      200
#define NP_B4_MAX_MSG       256
#define NP_B4_MAX_CODE       64
#define NP_B4_MAX_SOURCE    120
#define NP_B4_MAX_FIXES      32
#define NP_B4_MAX_FIXTEXT   512
#define NP_B4_MAX_REASON    192
#define NP_B4_MAX_CTX      12288
#define NP_B4_MAX_RENDER   16384
#define NP_B4_MAX_NOTE      256

/* 严重度：值与 CUI_SEVERITY_* 一致，UI 可直接 cast。 */
typedef enum {
    NP_B4_SEV_ERROR = 0,
    NP_B4_SEV_WARNING = 1,
    NP_B4_SEV_INFO = 2,
    NP_B4_SEV_HINT = 3
} np_b4_severity_t;

/* 诊断来源类别（可追溯） */
typedef enum {
    NP_B4_SRC_UNKNOWN = 0,
    NP_B4_SRC_COMPILE,   /* 编译器输出（GCC/Clang/MSVC） */
    NP_B4_SRC_SYNTAX,    /* 语法/lint 检查 */
    NP_B4_SRC_SEARCH,    /* 搜索结果 */
    NP_B4_SRC_LINT,      /* 静态分析 */
    NP_B4_SRC_AI         /* AI 回填诊断 */
} np_b4_source_kind_t;

typedef enum {
    NP_B4_OK = 0,
    NP_B4_ERR_ARG,
    NP_B4_ERR_FULL,
    NP_B4_ERR_PARSE,     /* 无可解析诊断 */
    NP_B4_ERR_NOFIX      /* 无有效修复候选 */
} np_b4_status_t;
const char *np_b4_status_name(np_b4_status_t s);
const char *np_b4_severity_name(np_b4_severity_t s);
const char *np_b4_source_kind_name(np_b4_source_kind_t s);

/* 单条诊断：file/line/column 为回跳锚点（has_location=false 时不可跳）。 */
typedef struct {
    int                  index;
    np_b4_severity_t     severity;
    np_b4_source_kind_t  source_kind;
    char                 file[NP_B4_MAX_FILE];
    int                  line;      /* 1-based；0 表示未解析到 */
    int                  column;    /* 1-based；0 表示未解析到 */
    char                 code[NP_B4_MAX_CODE];     /* -Wunused / C1234 / ... */
    char                 message[NP_B4_MAX_MSG];
    char                 source[NP_B4_MAX_SOURCE]; /* 来源标记（工具名/调用方） */
    bool                 has_location;
    bool                 candidate; /* 恒 true：候选·待确认 */
    bool                 from_ai;   /* 是否来自 AI 回填 */
} np_b4_problem_t;

typedef struct {
    int              n;
    np_b4_problem_t  items[NP_B4_MAX_PROBLEMS];
    char             source[NP_B4_MAX_SOURCE];
    int              n_duplicates;   /* 去重丢弃数 */
    int              n_no_location;  /* 无位置诊断数 */
    bool             truncated;
    bool             ai_used;
    char             note[NP_B4_MAX_NOTE];
} np_b4_result_t;

/* 修复候选：对某条诊断的修复建议；恒 candidate=true，不自动写入。 */
typedef struct {
    int   problem_index;             /* 指向 np_b4_result_t.items 的 index */
    char  fixed_text[NP_B4_MAX_FIXTEXT];
    char  reason[NP_B4_MAX_REASON];
    int   conf;                      /* 0..100 */
    bool  candidate;                 /* 恒 true */
    bool  ai_used;
} np_b4_fix_t;

typedef struct {
    int           n;
    np_b4_fix_t   items[NP_B4_MAX_FIXES];
    char          source[NP_B4_MAX_SOURCE];
    int           n_rejected;        /* 格式非法/索引越界被拒数 */
    bool          ai_used;           /* 是否有 AI 回填的有效候选 */
    bool          truncated;
    char          note[NP_B4_MAX_NOTE];
} np_b4_fixset_t;

void np_b4_result_init(np_b4_result_t *r);
void np_b4_fixset_init(np_b4_fixset_t *f);

/* 手动添加一条诊断（带去重：file+line+column+code+message 相同视为重复）。 */
np_b4_status_t np_b4_add(np_b4_result_t *r, np_b4_severity_t sev,
                         np_b4_source_kind_t kind, const char *file,
                         int line, int column, const char *code,
                         const char *message, const char *source);

/* 逐行解析诊断日志（多格式），追加到 r。out_added 可为 NULL。
 * 支持：
 *   file.c:12:5: error: msg [-Wflag]   (GCC/Clang)
 *   file.c:12: warning: msg            (简化 POSIX)
 *   file(12,5): error C1234: msg       (MSVC)
 *   file.c:12: msg                     (搜索结果)
 *   ERROR: msg / 错误: msg             (无位置)
 * 返回 OK（至少解析 1 条）、ERR_PARSE（0 条）、ERR_ARG。 */
np_b4_status_t np_b4_parse_log(np_b4_result_t *r, const char *text,
                               const char *source, int *out_added);

/* 按严重度 → 文件 → 行 → 列 稳定排序（不改 index 字段，保留原序引用）。 */
void np_b4_sort(np_b4_result_t *r);

/* 取诊断（越界返回 NULL）。 */
const np_b4_problem_t *np_b4_get(const np_b4_result_t *r, int index);

/* 为注入 AI 构造修复上下文（诊断清单 + 输出格式约定，无二进制字节）。 */
int np_b4_build_context(const np_b4_result_t *r, const np_b4_fixset_t *f,
                        char *out, size_t cap);

/* AI 回填回调：输入修复上下文，输出修复候选文本。返回 false = 不可用
 * （fail-closed，不产生修复候选）。UI 应以剪贴板回填实现，不联网/spawn。 */
typedef bool (*np_b4_fix_fn)(const char *context, char *out, size_t cap,
                             void *user);

/* AI 回填解析：格式逐行 `index|fixed_text|reason|conf`。
 * 索引越界 / 格式非法 → 计入 n_rejected 并跳过；无有效候选 → ERR_NOFIX。 */
np_b4_status_t np_b4_apply_ai(np_b4_fixset_t *f, const np_b4_result_t *r,
                              const char *ai_text);

/* 渲染 Markdown 报告（provenance + 诊断 + 修复候选 + 诚实边界）。 */
int np_b4_render(const np_b4_result_t *r, const np_b4_fixset_t *f,
                 char *out, size_t cap);

/* 一键收集：解析日志 → 排序 →（可选）调用 AI 回调生成修复候选。 */
np_b4_status_t np_b4_collect(np_b4_result_t *r, np_b4_fixset_t *f,
                             const char *log_text, const char *source,
                             np_b4_fix_fn fix_fn, void *user);

#ifdef __cplusplus
}
#endif
#endif /* NP_B4DIAG_H */
