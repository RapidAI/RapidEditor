/* np_dc4.h — DC4: 控制流到高级结构还原（候选·待确认）.
 *
 * 文档要求（DC4 · S2 · P1）：CFG → if/for/while/switch 候选结构；
 * 与反汇编视图并排对照；每个结构可回跳到对应基本块。
 *
 * 安全红线 / 诚实边界：
 *  - 本模块<b>只读</b>：消费 R3 CFG，不改任何字节/文件；
 *  - CFG 结构识别是<b>启发式候选</b>（L2 工具推导，非确定性反编译），
 *    每个结构带置信度与「证据边」，可回跳到基本块与指令 offset；
 *  - 不上传二进制、不访问网络、不 spawn 进程；不写符号表；
 *  - 未经 DC5 等价验证不得把结构标为「已还原」。
 *
 * 识别范围（保守）：
 *  - if / if-else：一个条件块有 JCC_TAKEN + FALLTHROUGH 两条边；
 *  - while / do-while：识别回边（to<=from 的块 id）配合条件块；
 *  - for：条件块 + 回边 + 递增块（出现 add/sub/inc 文本）；
 *  - switch：一个块有 >=3 条 JCC_TAKEN 边指向不同目标。
 *  识别不出高级语义时只给「顺序块」候选，不臆造结构。
 */
#ifndef NP_DC4_H
#define NP_DC4_H

#include "np_cfg.h"
#include "np_disasm.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NP_DC4_MAX_STRUCTS 64
#define NP_DC4_MAX_NAME    96
#define NP_DC4_MAX_SOURCE  200
#define NP_DC4_MAX_PSEUDO  200
#define NP_DC4_MAX_RENDER  16384

typedef enum {
    NP_DC4_OK = 0,
    NP_DC4_ERR_ARG,
    NP_DC4_ERR_NOCFG,
    NP_DC4_ERR_NOFUNC,
    NP_DC4_ERR_FULL
} np_dc4_status_t;
const char *np_dc4_status_name(np_dc4_status_t s);

/* 候选高级结构类型 */
typedef enum {
    NP_DC4_S_SEQ = 0,    /* 顺序块（识别不出分支结构时的保守候选） */
    NP_DC4_S_IF,
    NP_DC4_S_IFELSE,
    NP_DC4_S_WHILE,
    NP_DC4_S_DOWHILE,
    NP_DC4_S_FOR,
    NP_DC4_S_SWITCH
} np_dc4_struct_kind_t;
const char *np_dc4_struct_kind_name(np_dc4_struct_kind_t k);

/* 结构引用的基本块/指令锚点（供回跳核验） */
typedef struct {
    size_t   block_id;      /* 基本块 id（SIZE_MAX=无） */
    size_t   insn;          /* 指令下标（SIZE_MAX=无） */
    size_t   offset;        /* 文件字节偏移（SIZE_MAX=无） */
    uint64_t addr;          /* 虚拟地址 */
} np_dc4_anchor_t;

/* 单个候选结构 */
typedef struct {
    np_dc4_struct_kind_t kind;
    char     subject[NP_DC4_MAX_NAME];       /* 结构名/标签 */
    char     pseudo[NP_DC4_MAX_PSEUDO];      /* 候选高级结构示意（非源码） */
    int      conf;                           /* 0..100 启发式置信度 */
    bool     candidate;                      /* 恒 true */
    np_dc4_anchor_t head;                    /* 结构头（条件块入口） */
    np_dc4_anchor_t body;                    /* 主体块入口 */
    np_dc4_anchor_t tail;                    /* 后继/合并块入口 */
    int      nblocks;                        /* 涉及基本块数 */
    int      nedges;                         /* 作为证据的 CFG 边数 */
} np_dc4_struct_t;

/* 还原结果 */
typedef struct {
    char     source[NP_DC4_MAX_SOURCE];
    char     func_name[NP_DC4_MAX_NAME];
    uint64_t func_addr;
    int      nstructs;
    np_dc4_struct_t structs[NP_DC4_MAX_STRUCTS];
} np_dc4_result_t;

/* 从 R3 CFG 还原函数的候选高级结构（只读）。
 * g 为 R3 结果；func_index 为目标函数下标（-1 表示整个图）；
 * insns/n 为 R2 指令（用于把块锚点映射到 offset，可为 NULL）；
 * source 为引用协议文件名。 */
np_dc4_status_t np_dc4_restore(const np_cfg_graph_t *g, int func_index,
                               const np_disasm_insn_t *insns, size_t n,
                               const char *source, np_dc4_result_t *out);

/* 按 offset 查包含它的候选结构（返回结构下标，-1 无）。 */
int np_dc4_struct_for_offset(const np_dc4_result_t *r, size_t offset);

/* 渲染 Markdown（provenance、候选标注、结构与回跳锚点）。 */
int np_dc4_render(const np_dc4_result_t *r, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
#endif /* NP_DC4_H */
