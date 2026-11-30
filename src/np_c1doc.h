/* np_c1doc.h — C1: 文档专属智能（Markdown 大纲改写 · Mermaid 校验 ·
 *                      HTML 元素级定位 · LaTeX l.NN 日志串接）.
 *
 * 文档要求（C1 · S1 · P2）：
 *   「编辑、预览、诊断三块能力尚未被 AI 串起来，这是与通用聊天工具的最大差异。
 *     Markdown 大纲改写 / 表格与 Mermaid 校验；LaTeX 公式表格 + Synctex 定位；
 *     HTML 点选元素→源码定位→改样式。」
 *
 * 与现有实现的关系（不重复造轮子）：
 *   - Synctex 定位已存在（np_synctex / np_tex_locate_source / np_goto_tex_source），
 *     本模块只补「编译日志 → 结构化诊断」一步；
 *   - LaTeX 公式/表格已存在（np_latex_table / np_latex_tidy），不重做；
 *   - HTML 点击→源码已有文本匹配链（np_http_take_click + np_source_span），
 *     本模块补元素级结构清单（跳转列表）与 AI 改样式上下文；
 *   - Markdown 大纲（全文扫描/改写候选）与 Mermaid 静态校验为全新增量；
 *     np_b4_parse_log 不覆盖 LaTeX 的 l.NN 多行格式，故在此提供专用解析。
 *
 * 安全红线 / 诚实边界：
 *   - 全部只读解析；AI 改写候选必须经 UI 逐条确认后由既有 splice/diff 链落盘，
 *     本模块绝不直接修改文档或文件；
 *   - 严重度取值与 CUI_SEVERITY_* 一致（ERROR=0/WARNING/INFO/HINT），UI 可直接
 *     cast 喂 cui_problems_ex；
 *   - 所有结果 candidate 恒为 true（候选·待确认）；不联网、不 spawn。
 */
#ifndef NP_C1DOC_H
#define NP_C1DOC_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------- 容量 -- */
#define NP_C1_MAX_ITEMS   64      /* 大纲/元素清单上限 */
#define NP_C1_MAX_TITLE   160     /* 标题/标签缓冲 */
#define NP_C1_MAX_MSG     192     /* 诊断消息缓冲 */
#define NP_C1_MAX_BLOCKS  8       /* Mermaid 围栏块上限 */
#define NP_C1_MAX_BLOCK   8192    /* 单块内容缓冲 */
#define NP_C1_MAX_DIAGS   32      /* 诊断条数上限 */
#define NP_C1_MAX_SOURCE  48      /* provenance 来源串 */
#define NP_C1_MAX_RENDER  12288   /* 报告渲染缓冲 */

/* 错误码。 */
typedef enum {
    NP_C1_OK = 0,
    NP_C1_ERR_ARG = 1,            /* 空指针参数 */
    NP_C1_ERR_EMPTY = 2,          /* 无有效内容（如全文无标题/无围栏块） */
    NP_C1_ERR_PARSE = 3,          /* 输入无法解析（回填协议非法等） */
    NP_C1_ERR_NOFIX = 4           /* 回填后无有效候选 */
} np_c1_status_t;

/* 严重度：值与 CUI_SEVERITY_* 一致。 */
typedef enum {
    NP_C1_SEV_ERROR = 0,
    NP_C1_SEV_WARNING = 1,
    NP_C1_SEV_INFO = 2,
    NP_C1_SEV_HINT = 3
} np_c1_severity_t;

const char *np_c1_status_name(np_c1_status_t s);
const char *np_c1_severity_name(np_c1_severity_t s);

/* ------------------------------------------------------------ 通用诊断 -- */
typedef struct {
    np_c1_severity_t severity;
    char message[NP_C1_MAX_MSG];
    int  line;                    /* 1-based；0 = 未知位置 */
    int  column;                  /* 1-based；0 = 未知 */
    char code[24];                /* 如 "MM-TYPE" / "TEX-LNN" / "MM-B2" */
} np_c1_diag_t;

typedef struct {
    int  n;
    np_c1_diag_t items[NP_C1_MAX_DIAGS];
    int  n_error, n_warning;
    bool truncated;               /* 超出上限被截断 */
    bool candidate;               /* 恒 true：静态校验结论·待确认 */
    char source[NP_C1_MAX_SOURCE];
} np_c1_diaglist_t;

/* 渲染诊断清单为可读报告（含统计头）。返回写入长度，负值 = 错误码。 */
int np_c1_render_diags(const np_c1_diaglist_t *dl, char *out, size_t cap);

/* ------------------------------------------------------ Markdown 大纲 -- */
typedef struct {
    int  level;                   /* 1..6 */
    char title[NP_C1_MAX_TITLE];  /* 剥离 # 与尾部 # 的标题文本 */
    int  line;                    /* 1-based 行号 */
    int  offset;                  /* 字节偏移（指向行首 '#'） */
    int  len;                     /* 该标题行的字节长度（不含换行） */
} np_c1_outline_item_t;

typedef struct {
    int  n;
    np_c1_outline_item_t items[NP_C1_MAX_ITEMS];
    bool truncated;
    bool candidate;               /* 恒 true */
    int  n_skipped_fence;         /* 代码围栏内被跳过的疑似标题行数 */
    char source[NP_C1_MAX_SOURCE];
} np_c1_outline_t;

/* 全文 ATX 标题扫描：^#{1,6}\s（跳过 ``` 围栏内的行；尾部 ### 剥离）。
 * 空文本/无标题返回 NP_C1_ERR_EMPTY（out 仍置零）。 */
np_c1_status_t np_c1_md_outline(const char *text, size_t len, np_c1_outline_t *out);

/* 大纲 AI 改写上下文：列出标题 + 改写协议教学（index|new_level|new_title|
 * |reason|conf 逐行）。instruction 为用户的改写意图（可 NULL）。 */
int np_c1_outline_context(const np_c1_outline_t *o, const char *instruction,
                          char *out, size_t cap);

typedef struct {
    int  index;                   /* 对应 outline.items 下标 */
    int  new_level;               /* 1..6；与原值相同 = 只改标题 */
    char new_title[NP_C1_MAX_TITLE];
    char reason[NP_C1_MAX_MSG];
    double conf;                  /* 0..1（越界钳制） */
    bool candidate;               /* 恒 true */
} np_c1_rw_t;

typedef struct {
    int  n;
    np_c1_rw_t items[NP_C1_MAX_ITEMS];
    int  n_rejected;              /* 协议非法/越界被拒行数 */
    bool ai_used;
    bool truncated;
    char source[NP_C1_MAX_SOURCE];
} np_c1_rwset_t;

/* 解析 AI 回填文本为改写候选（逐行 index|new_level|new_title|reason|conf）。
 * 全部非法 → NP_C1_ERR_NOFIX。只产出候选，不改文档。 */
np_c1_status_t np_c1_outline_apply_ai(const np_c1_outline_t *o,
                                      const char *ai_text, np_c1_rwset_t *out);

/* -------------------------------------------------------- Mermaid 校验 -- */
typedef struct {
    int  start_line;              /* 围栏 ``` 行（1-based） */
    int  end_line;                /* 结束围栏行；未闭合 = 0 */
    int  offset;                  /* 块内容首行字节偏移 */
    int  content_len;
    char text[NP_C1_MAX_BLOCK];   /* 围栏内原文（含换行） */
} np_c1_mm_block_t;

typedef struct {
    int  n;
    np_c1_mm_block_t blocks[NP_C1_MAX_BLOCKS];
    bool truncated;
    bool candidate;               /* 恒 true */
} np_c1_mmlist_t;

/* 提取 ```mermaid 围栏块（info 大小写无关前缀匹配）。无块 → NP_C1_ERR_EMPTY。 */
np_c1_status_t np_c1_mm_scan(const char *text, size_t len, np_c1_mmlist_t *out);

/* 对每个块做静态校验（对齐 vendor CUI 预览子集的已知行为）：
 *   - 首个非注释行必须是 graph/flowchart（大小写无关）→ 否则 ERROR；
 *   - 方向 token 非 TD/TB/LR/BT/RL → WARNING；
 *   - subgraph/classDef/style/click 等子集外指令 → WARNING（预览将被忽略）；
 *   - 节点形状括号 [ ( { ( ( 不配对 → ERROR；
 *   - 裸 -> 箭头（非 --> 或 -.->）→ WARNING；
 *   - 空块 → ERROR（预览回退为代码块）。
 * 结果为候选性静态结论，不代表渲染必失败。 */
np_c1_status_t np_c1_mm_validate(const np_c1_mmlist_t *ml, np_c1_diaglist_t *out);

/* Mermaid AI 修复上下文：块原文 + 校验诊断 + 修复要求（走既有 AI Diff 链）。 */
int np_c1_mm_context(const np_c1_mmlist_t *ml, const np_c1_diaglist_t *dl,
                     char *out, size_t cap);

/* ------------------------------------------------------ HTML 元素定位 -- */
typedef enum {
    NP_C1_EL_HEADING = 0,         /* h1..h6 */
    NP_C1_EL_IMAGE,               /* img（label=alt，attr=src） */
    NP_C1_EL_LINK,                /* a（label=文本，attr=href） */
    NP_C1_EL_SECTION              /* section/div with id（label=id） */
} np_c1_el_kind_t;

const char *np_c1_el_kind_name(np_c1_el_kind_t k);

typedef struct {
    np_c1_el_kind_t kind;
    char label[NP_C1_MAX_TITLE];  /* 展示文本 */
    char attr[NP_C1_MAX_TITLE];   /* 关键属性值（src/href/id） */
    int  line;                    /* 1-based */
    int  offset;                  /* '<' 的字节偏移 */
    int  len;                     /* 开标签长度（至少含 '>'） */
} np_c1_el_t;

typedef struct {
    int  n;
    np_c1_el_t items[NP_C1_MAX_ITEMS];
    bool truncated;
    bool candidate;               /* 恒 true */
    char source[NP_C1_MAX_SOURCE];
} np_c1_elements_t;

/* 结构化元素扫描（用于预览侧跳转列表与改样式上下文）。 */
np_c1_status_t np_c1_html_scan(const char *text, size_t len, np_c1_elements_t *out);

/* HTML 改样式 AI 上下文：元素清单 + 源码行号 + 用户意图（走 AI Diff 链）。 */
int np_c1_html_context(const np_c1_elements_t *el, const char *instruction,
                       char *out, size_t cap);

/* ---------------------------------------------------- LaTeX l.NN 日志 -- */
/* 解析 LaTeX 编译日志（pdflatex nonstopmode）为诊断：
 *   - "! <msg>" 后跟 "l.<NN>" → ERROR（行号 NN）；
 *   - "LaTeX Error:" / "! LaTeX Error:" → ERROR；"LaTeX Warning:" → WARNING；
 *   - "! Emergency stop." 等无 l.NN 的致命错误 → ERROR（line=0）。
 * 其余行忽略。 */
np_c1_status_t np_c1_tex_log(const char *log, np_c1_diaglist_t *out);

#ifdef __cplusplus
}
#endif
#endif /* NP_C1DOC_H */
