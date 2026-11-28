/* np_dc3.h — DC3: 类型与函数签名推断（候选·待确认）.
 *
 * 文档要求（DC3 · S2 · P1）：伪代码变量是裸整型/指针，调用约定不明；
 * 基于调用点、寄存器使用、字符串引用推断 struct/enum/参数类型；
 * 每条推断带置信度与证据，未确认不写入符号表。
 *
 * 安全红线 / 诚实边界：
 *  - 本模块<b>只读</b>：消费 R2 指令 + R3 CFG + DC1 伪代码候选，不改字节/文件；
 *  - 全部输出是<b>候选推断</b>，evidence 指向具体指令 offset/addr，
 *    conf 为启发式置信度；<b>不写符号表</b>（本模块根本没有符号表写入 API），
 *    未确认的推断不会进入任何符号/命名事实；
 *  - 推断基于文本启发式（寄存器宽度、ret 前使用、栈槽、cmp 离散常量），
 *    <b>不是类型恢复的确定性结论</b>；不上传二进制、不访问网络、不 spawn 进程；
 *  - 未经 DC5 等价验证不得把推断标为「已确认/已还原」。
 */
#ifndef NP_DC3_H
#define NP_DC3_H

#include "np_decomp.h"
#include "np_cfg.h"
#include "np_disasm.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NP_DC3_MAX_INFERS  32
#define NP_DC3_MAX_EVID    6
#define NP_DC3_MAX_EVIDLEN 120
#define NP_DC3_MAX_NAME    96
#define NP_DC3_MAX_SIG     256
#define NP_DC3_MAX_SOURCE  200
#define NP_DC3_MAX_RENDER  16384

typedef enum {
    NP_DC3_OK = 0,
    NP_DC3_ERR_ARG,
    NP_DC3_ERR_NOFUNC,
    NP_DC3_ERR_FULL
} np_dc3_status_t;
const char *np_dc3_status_name(np_dc3_status_t s);

/* 推断出的类型类别（全部为候选） */
typedef enum {
    NP_DC3_TY_UNKNOWN = 0,
    NP_DC3_TY_VOID,
    NP_DC3_TY_INT,
    NP_DC3_TY_UINT,
    NP_DC3_TY_PTR,
    NP_DC3_TY_CHARPTR,
    NP_DC3_TY_SIZE_T,
    NP_DC3_TY_BOOL,
    NP_DC3_TY_STRUCT,
    NP_DC3_TY_ENUM
} np_dc3_type_t;
const char *np_dc3_type_name(np_dc3_type_t t);

/* 证据来源 */
typedef enum {
    NP_DC3_EV_RET_REG = 0,   /* ret 前返回值寄存器使用 */
    NP_DC3_EV_ARG_REG,       /* 参数寄存器写（宽度提示类型） */
    NP_DC3_EV_STR_REF,       /* rip 相对字符串引用 */
    NP_DC3_EV_STACK_SLOT,    /* 连续栈槽 → struct 候选 */
    NP_DC3_EV_CMP_CONST,     /* cmp 离散小常量 → enum 候选 */
    NP_DC3_EV_CALL_SITE      /* 调用点（调用约定提示） */
} np_dc3_evidence_kind_t;
const char *np_dc3_evidence_kind_name(np_dc3_evidence_kind_t k);

/* 单条证据：指向一条具体指令（供回跳核验） */
typedef struct {
    np_dc3_evidence_kind_t kind;
    size_t   offset;                       /* 文件字节偏移（SIZE_MAX=未知） */
    uint64_t addr;                         /* 虚拟地址 */
    char     text[NP_DC3_MAX_EVIDLEN];     /* 指令文本 */
} np_dc3_evidence_t;

/* 单条类型推断 */
typedef struct {
    np_dc3_type_t type;
    char     subject[NP_DC3_MAX_NAME];     /* 推断对象：ret / arg0 / arg1 / local@rbp-0x18 ... */
    char     type_expr[NP_DC3_MAX_NAME];   /* 候选类型表达式，如 "char *" / "struct candidate" */
    int      conf;                         /* 0..100 启发式置信度 */
    bool     candidate;                    /* 恒 true：候选·待确认 */
    bool     in_symbol_table;              /* 恒 false：未确认不写入符号表 */
    int      nevidence;
    np_dc3_evidence_t ev[NP_DC3_MAX_EVID];
} np_dc3_infer_t;

/* 推断结果 */
typedef struct {
    char     source[NP_DC3_MAX_SOURCE];
    char     func_name[NP_DC3_MAX_NAME];
    uint64_t func_addr;
    char     signature[NP_DC3_MAX_SIG];    /* 候选函数签名（仅提示，非事实） */
    np_dc3_type_t ret_type;
    int      nparams;                       /* 推断出的参数个数（0..6） */
    int      ninfers;
    np_dc3_infer_t infers[NP_DC3_MAX_INFERS];
} np_dc3_result_t;

/* 从指令/CFG/DC1 候选推断函数类型与签名（只读）。
 * insns/n 为 R2 结果；g 为 R3 结果（可 NULL）；dc 为 DC1 候选（可 NULL，
 * 用于补充 provenance）；func_index 为目标函数下标（-1 表示整段当作一个函数）。 */
np_dc3_status_t np_dc3_infer(const np_disasm_insn_t *insns, size_t n,
                             const np_cfg_graph_t *g, int func_index,
                             const np_dc_result_t *dc, const char *source,
                             np_dc3_result_t *out);

/* 按 offset 查包含它的推断（返回推断下标，-1 无）。 */
int np_dc3_infer_for_offset(const np_dc3_result_t *r, size_t offset);

/* 渲染 Markdown（provenance、候选标注、逐条证据/置信度/未写符号表声明）。 */
int np_dc3_render(const np_dc3_result_t *r, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
#endif /* NP_DC3_H */
