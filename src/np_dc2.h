/* np_dc2.h — DC2: AI 函数级高级源码生成（候选·待确认）.
 *
 * 文档要求（DC2 · S2 · P0）：选函数 → AI 生成候选源码（C/C++/Rust/伪代码）；
 * 逐行绑定指令 offset；标「候选·待确认」，不覆盖原文件。
 *
 * 安全红线：
 *  - 本模块<b>只读</b>：消费 DC1 伪代码候选 + R3 CFG，不改任何字节/文件；
 *  - AI 生成通过<b>注入回调</b>接入（本模块不 spawn 进程、不访问网络、不硬链
 *    LLM）；上下文包只含本地已解码的伪代码/CFG 摘要，<b>不上传二进制内容</b>；
 *  - 后端输出视为<b>不可信输入</b>：剥离控制字符、有界截断、PII 形态脱敏；
 *  - 所有输出标注<b>候选·待确认</b>，不覆盖原文件，不写回二进制；
 *    未经 DC5 等价验证不得标为等价。
 *
 * 诚实边界：内置模板生成器只做<b>函数签名模板化</b>（C/C++/Rust/伪代码），
 * 函数体仍是 DC1 伪代码，<b>不是高级语言翻译</b>；AI 后端的正确性由后端负责，
 * 本模块只做统一封装、清洗与 offset 锚点映射。offset 只在后端显式声明锚点时
 * 建立，否则置 SIZE_MAX，不猜测。DC5 等价验证走 np_deq。
 */
#ifndef NP_DC2_H
#define NP_DC2_H

#include "np_decomp.h"
#include "np_cfg.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NP_DC2_MAX_LINES  256
#define NP_DC2_MAX_LINE   200
#define NP_DC2_MAX_NAME   96
#define NP_DC2_MAX_CODE   24576
#define NP_DC2_MAX_SOURCE 200
#define NP_DC2_MAX_CTX    8192

typedef enum {
    NP_DC2_OK = 0,
    NP_DC2_ERR_ARG,
    NP_DC2_ERR_FULL,
    NP_DC2_ERR_BACKEND,
    NP_DC2_ERR_UNSUPPORTED
} np_dc2_status_t;
const char *np_dc2_status_name(np_dc2_status_t s);

/* 目标语言（内置模板仅模板化函数签名，语句仍为 DC1 伪代码） */
typedef enum {
    NP_DC2_C = 0,
    NP_DC2_CPP,
    NP_DC2_RUST,
    NP_DC2_PSEUDO
} np_dc2_lang_t;
const char *np_dc2_lang_name(np_dc2_lang_t lang);

/* 候选源码行 + offset 映射（逐行绑定指令偏移，供回跳核验） */
typedef struct {
    int      line_no;        /* 1-based 行号 */
    size_t   offset;         /* 文件字节偏移（SIZE_MAX=无对应指令/无锚点） */
    uint64_t addr;           /* 虚拟地址（无锚点时为 0） */
    char     text[NP_DC2_MAX_LINE];
} np_dc2_line_t;

typedef struct {
    np_dc2_lang_t lang;
    char     source[NP_DC2_MAX_SOURCE];   /* 引用协议文件名 */
    char     func_name[NP_DC2_MAX_NAME];
    uint64_t func_addr;
    int      conf;                       /* 0..100 保守置信度 */
    bool     candidate;                  /* 恒 true：候选·待确认 */
    bool     from_ai;                    /* true=注入后端，false=内置模板 */
    int      nlines;
    np_dc2_line_t lines[NP_DC2_MAX_LINES];
    char     code[NP_DC2_MAX_CODE];       /* 完整源码文本（含 provenance 头） */
} np_dc2_result_t;

/* AI 后端回调：给定结构化上下文包与目标语言，把候选源码写入 out（有界）。
 * 每行可用 at 0xADDR 或 at off:0xOFF 形式的锚点声明映射（写成行内标记即可，
 * 例如 at0x / atoff0x 后跟十六进制），无锚点的行 offset=SIZE_MAX，不猜测。
 * 返回 true 成功。后端只在本地运行；本模块不传二进制内容、不访问网络。
 * user 为后端自有状态（命令模板/进程管理等）。 */
typedef bool (*np_dc2_generate_fn)(const char *context, np_dc2_lang_t lang,
                                   char *out, size_t cap, void *user);

/* 构造给 AI 的结构化上下文包（只读）：来源、函数、CFG 摘要、DC1 逐行伪代码
 * （带 offset/addr 锚点）与「候选·待确认/不得声称等价」要求。返回写入字节数，
 * -1 表示参数错或容量不足。 */
int np_dc2_build_context(const np_dc_result_t *dc, const np_cfg_graph_t *g,
                         char *out, size_t cap);

/* 内置模板生成：从 DC1 候选产出目标语言的函数签名骨架（仅签名模板化，
 * 函数体仍为 DC1 伪代码；not a real translation）。 */
np_dc2_status_t np_dc2_generate_builtin(const np_dc_result_t *dc,
                                        np_dc2_lang_t lang,
                                        const char *source,
                                        np_dc2_result_t *out);

/* 注入 AI 后端生成：调用回调，清洗输出并解析锚点建立 offset 映射。
 * 失败/输出为空时不猜测，返回 NP_DC2_ERR_BACKEND。 */
np_dc2_status_t np_dc2_generate_external(const np_dc_result_t *dc,
                                         np_dc2_lang_t lang,
                                         np_dc2_generate_fn fn, void *user,
                                         const char *source,
                                         np_dc2_result_t *out);

/* 查询：包含 offset 的候选源码行号（不存在返回 -1）。 */
int np_dc2_line_for_offset(const np_dc2_result_t *r, size_t offset);

/* 查询：行号的 offset（越界返回 SIZE_MAX）。 */
size_t np_dc2_offset_for_line(const np_dc2_result_t *r, int line_no);

/* 不可信输出清洗（复用 DC1 的清洗：控制字符/DEL 剥离 + 有界截断）。 */
void np_dc2_sanitize(const char *in, char *out, size_t cap);

/* 渲染 Markdown（带 provenance、候选标注、逐行 offset 映射）。 */
int np_dc2_render(const np_dc2_result_t *r, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
#endif /* NP_DC2_H */
