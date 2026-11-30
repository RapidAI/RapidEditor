/* np_c3act.h — C3: 智能动作包（导入/导出）.
 *
 * 文档要求（C3 · S2 · P2 · S）：
 *   「自定义动作只在 config.ini，无法共享。
 *     → JSON 规则包带 track 标签、适用文件类型/魔数、上下文策略、输出处理。」
 *
 * 与现有实现的关系（不重复造轮子）：
 *   - 自定义 AI 动作本体已存在（rapideditor.c np_ai_action{name,inst}，
 *     config.ini aiact<N>_name/inst 键，上限 8 条）；本模块只补「包」这一层：
 *     导出（内存动作 → JSON 文本）、导入（JSON 文本 → 校验 → 按名合并）、
 *     元数据（track/文件类型/魔数/上下文策略/输出处理）的打包与解包；
 *   - 动作的执行链、AI 面板、config.ini 读写均不在此模块；
 *   - np_skillmgr(X3/X4) 管「技能/MCP 扩展包」安装到磁盘目录，与本模块
 *     「动作规则包（剪贴板/文本级共享）」形态不同，互不替代。
 *
 * 安全红线 / 诚实边界：
 *   - 全程只读内存操作，不写文件、不联网、不 spawn；
 *   - 导入 fail-closed：JSON 语法错/必填缺失/未知枚举/超长字段/超量动作
 *     一律整体拒绝（返回错误码 + 出错行号），绝不部分导入；
 *   - merge 按名精确匹配去重：同名替换、新名追加；容量不足整体拒绝；
 *   - 元数据经 aiact<N>_meta 单行键持久化（track|filetypes|magic|ctx|out），
 *     字段禁止 '|'（打包时拒绝），magic 仅允许 hex 与空白；
 *   - 所有输出均为「候选·待确认」：导入只改内存动作表，由用户在动作
 *     对话框中查看/编辑/删除。
 */
#ifndef NP_C3ACT_H
#define NP_C3ACT_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------- 容量 -- */
#define NP_C3_NAME_CAP      48    /* 与 np_ai_action.name 对齐 */
#define NP_C3_INST_CAP      512   /* 与 np_ai_action.inst 对齐 */
#define NP_C3_FILETYPES_CAP 96    /* 逗号分隔 "*.md,*.tex" */
#define NP_C3_MAGIC_CAP     48    /* hex 字节序列 "89 50 4E 47" */
#define NP_C3_PKG_NAME_CAP  64
#define NP_C3_VERSION_CAP   16
#define NP_C3_AUTHOR_CAP    64
#define NP_C3_MAX_ACTIONS   32    /* 包内动作上限 */
#define NP_C3_MAX_EXPORT    (NP_C3_MAX_ACTIONS * NP_C3_INST_CAP * 2)
#define NP_C3_MAX_RENDER    8192  /* 报告/日志缓冲 */

/* 错误码。 */
typedef enum {
    NP_C3_OK = 0,
    NP_C3_ERR_ARG = 1,        /* 空指针参数 */
    NP_C3_ERR_PARSE = 2,      /* JSON 语法/结构错误（err_line 有效） */
    NP_C3_ERR_BAD = 3,        /* 字段非法：未知枚举/超长/必填缺失/格式不符 */
    NP_C3_ERR_FULL = 4        /* 动作数或输出缓冲超限 */
} np_c3_status_t;

/* track 标签：动作适用的编辑器轨道。
 * 注意 BOTH=0：零初始化即默认值（旧 config 无元数据键时语义正确）。 */
enum {
    NP_C3_TRACK_BOTH = 0,     /* 两者（默认） */
    NP_C3_TRACK_TEXT = 1,     /* 文本轨 */
    NP_C3_TRACK_BINARY = 2    /* 二进制轨 */
};

/* 上下文策略：运行动作时附带多少上下文给 AI（SELECTION=0 同上为零默认）。 */
enum {
    NP_C3_CTX_SELECTION = 0,  /* 仅选区（默认） */
    NP_C3_CTX_NONE = 1,       /* 不附带 */
    NP_C3_CTX_FILE = 2,       /* 当前文件 */
    NP_C3_CTX_FULL = 3        /* 目录内关联文件 */
};

/* 输出处理：AI 结果如何落地。 */
enum {
    NP_C3_OUT_ANSWER = 0,     /* 仅回答/插入面板（默认） */
    NP_C3_OUT_DIFF = 1,       /* 走 AI Diff 审查 */
    NP_C3_OUT_INSERT = 2,     /* 插入光标处 */
    NP_C3_OUT_COPY = 3        /* 复制到剪贴板 */
};

/* 单条动作（np_ai_action 的超集；name/inst 与之逐字段兼容）。 */
typedef struct np_c3_action {
    char name[NP_C3_NAME_CAP];
    char inst[NP_C3_INST_CAP];
    int  track;                             /* NP_C3_TRACK_* */
    char filetypes[NP_C3_FILETYPES_CAP];    /* "*.md,*.tex"；空 = 不限 */
    char magic[NP_C3_MAGIC_CAP];            /* hex 字节前缀；空 = 不限 */
    int  ctx;                               /* NP_C3_CTX_* */
    int  out;                               /* NP_C3_OUT_* */
} np_c3_action_t;

/* 规则包（导入产物 / 导出输入）。约 25KB，栈上慎用，建议 static/堆。 */
typedef struct np_c3_package {
    char pkg_name[NP_C3_PKG_NAME_CAP];
    char version[NP_C3_VERSION_CAP];
    char author[NP_C3_AUTHOR_CAP];
    np_c3_action_t actions[NP_C3_MAX_ACTIONS];
    int  n;
} np_c3_package_t;

/* ------------------------------------------------------------- 枚举名 -- */
const char *np_c3_track_name(int t);
const char *np_c3_ctx_name(int c);
const char *np_c3_out_name(int o);
/* 解析枚举字符串；未知返回 -1。 */
int np_c3_track_parse(const char *s);
int np_c3_ctx_parse(const char *s);
int np_c3_out_parse(const char *s);

/* ------------------------------------------------------------- 导出 -- */
/* 把动作数组导出为 JSON 规则包文本（确定性顺序、UTF-8 保留、控制字符转义）。
 * 任意字段不足/超限 → ERR_FULL 且 out[0]='\0'（绝不输出半截 JSON）。 */
np_c3_status_t np_c3_export(const np_c3_action_t *acts, int n,
                            const char *pkg_name, const char *pkg_version,
                            const char *author,
                            char *out, size_t cap);

/* ------------------------------------------------------------- 导入 -- */
/* 解析 JSON 规则包。fail-closed：任何错误整体拒绝。
 * err_line（可 NULL）在 ERR_PARSE/ERR_BAD 时给出 1-based 行号。 */
np_c3_status_t np_c3_parse(const char *text, np_c3_package_t *pkg,
                           int *err_line);

/* 对已解析包做不变量复查（供 UI 在展示/合并前二次确认）。
 * msg（可 NULL）给出第一个问题的人类可读描述。 */
np_c3_status_t np_c3_validate(const np_c3_package_t *pkg,
                              char *msg, size_t msgcap);

/* 按名合并：同名替换、新名追加；合并后总数超 max → ERR_FULL 且
 * 不修改任何内容（两阶段：先计数后落盘）。log（可 NULL）追加人类可读
 * 变更清单（新增/替换/汇总）。 */
np_c3_status_t np_c3_merge(const np_c3_package_t *pkg,
                           np_c3_action_t *acts, int *count, int max,
                           char *log, size_t logcap);

/* ------------------------------------------------------- 适用性判定 -- */
/* 当前文档是否适用该动作：文件扩展名命中 filetypes 任一项（大小写不敏感）
 * 且内容前缀命中 magic（hex 解析后逐字节比较）。
 * filetypes 与 magic 均空 = 适配一切；magic 非空但无法解析 → false
 * （fail-closed）。head 为文档内容头部（可 NULL，此时只看扩展名）。 */
bool np_c3_matches_file(const np_c3_action_t *act,
                        const char *filename,
                        const unsigned char *head, size_t head_len);

/* ------------------------------------------------------------- 报告 -- */
np_c3_status_t np_c3_render(const np_c3_package_t *pkg, char *out, size_t cap);

/* ------------------------------------------------- config.ini 元数据 -- */
/* 单行打包/解包 aiact<N>_meta 键：
 *   "<track>|<filetypes>|<magic>|<ctx>|<out>"
 * filetypes/magic 内含 '|' → ERR_BAD；解包段数≠5 或枚举未知 → ERR_BAD。 */
np_c3_status_t np_c3_meta_pack(const np_c3_action_t *act, char *out, size_t cap);
np_c3_status_t np_c3_meta_unpack(const char *s, np_c3_action_t *act);

#ifdef __cplusplus
}
#endif

#endif /* NP_C3ACT_H */
