/* np_dc6.h — DC6: 模块级重构与依赖图（候选·L3 模块假设）.
 *
 * 文档要求（DC6 · S3 · P1 · 复审版蓝图 L326/L625/L631-634/L832/L994）：
 *  函数级源码无法回答「这个模块整体做什么」。多函数聚类 → 文件/模块候选；
 *  全局变量、导入导出、调用图与数据流摘要；每个模块附置信度与已知缺口。
 *
 * 分级事实原则（蓝图 L625/L631-634）：本模块产出属 <b>L3 模块假设</b>——
 *  低—中置信度，只作导航与假设，需人工确认与测试支撑；每一条模块候选
 *  都必须能向下回跳到函数、再回跳到指令与 offset。模块划分/整体用途
 *  摘要一律标「候选·未确认」，不得声称「已还原」或「等价」。
 *
 * 输入（均为本地结构，UI-free）：
 *  - np_cfg_graph_t：函数列表（start/end insn、addr、name、conf）与
 *    NP_CFG_E_CALL 边（from/to/target_addr/target_insn）→ 调用图；
 *  - np_bs_result_t：undefined 符号 = 导入、GLOBAL/WEAK 非函数
 *    符号 = 全局变量候选 → 全局/导入导出摘要；
 *  - 可选：DC1/DC2 的 func_name 作为聚类命名线索（不读取二进制内容）。
 *
 * 安全红线 / 诚实边界：
 *  - 只读：不改 CFG/符号/DC1-DC8 结果、不覆盖原文件、不写回二进制；
 *  - 不 spawn 进程、不访问网络；模块用途摘要只能通过注入式 AI 后端
 *    回调提供（由 UI 用剪贴板回填安全实现），内置启发式只做保守聚类，
 *    不臆造模块用途；
 *  - fail-closed：连通分量/证据不足时宁可标低置信度并列出已知缺口，
 *    不强行合并；未确认候选不得进入代码生成/写回；
 *  - provenance 完整：记录来源、聚类算法、CALL 边数、符号来源、AI 是否参与；
 *  - 无直接写字节 API；回写二进制一律由 DC8/A3 Patch Job 负责（本模块
 *    不提供写回路径）。
 */
#ifndef NP_DC6_H
#define NP_DC6_H

#include "np_cfg.h"
#include "np_binsummary.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NP_DC6_MAX_MODULES    32   /* 模块候选上限（控制结构体积） */
#define NP_DC6_MAX_FUNCS      64   /* 每模块函数数（对齐 NP_CFG_MAX_FUNCS） */
#define NP_DC6_MAX_NAME       96
#define NP_DC6_MAX_LABEL      200
#define NP_DC6_MAX_SUMMARY    512
#define NP_DC6_MAX_GAP        200
#define NP_DC6_MAX_GAPS       8    /* 每模块已知缺口条数 */
#define NP_DC6_MAX_EDGES      128  /* 每模块内部/跨模块调用边 */
#define NP_DC6_MAX_SYMBOLS    32   /* 每模块全局/导入符号 */
#define NP_DC6_MAX_CTX        12288
#define NP_DC6_MAX_RENDER     16384
#define NP_DC6_MIN_CLUSTER_CONF 20 /* 低于此置信度的聚类不产出模块 */

typedef enum {
    NP_DC6_OK = 0,
    NP_DC6_ERR_ARG,
    NP_DC6_ERR_FULL,
    NP_DC6_ERR_NOFUNC
} np_dc6_status_t;
const char *np_dc6_status_name(np_dc6_status_t s);

/* 模块聚类依据 */
typedef enum {
    NP_DC6_CLUSTER_CALLGRAPH = 0, /* 基于 CALL 边连通分量 */
    NP_DC6_CLUSTER_ADDR_RANGE     /* 基于地址邻近（无 CALL 证据时的降级） */
} np_dc6_cluster_t;
const char *np_dc6_cluster_name(np_dc6_cluster_t c);

/* 一个函数成员（含回跳锚点：函数 insn 范围 + 地址） */
typedef struct {
    char     name[NP_DC6_MAX_NAME];
    uint64_t addr;
    size_t   start_insn;          /* 回跳：CFG 指令索引 */
    size_t   end_insn;
    int      conf;                /* 该函数边界置信度（来自 CFG） */
} np_dc6_member_t;

/* 一条调用边（模块内部或跨模块） */
typedef struct {
    char     from_func[NP_DC6_MAX_NAME];
    char     to_func[NP_DC6_MAX_NAME];   /* 若为外部目标，填 "0xADDR" */
    uint64_t target_addr;
    bool     cross_module;               /* true=调用目标在别的模块/外部 */
    size_t   from_insn;                  /* 回跳锚点 */
} np_dc6_edge_t;

/* 一个全局/导入符号摘要 */
typedef struct {
    char     name[NP_DC6_MAX_NAME];
    char     kind[16];                   /* "global" / "import" / "weak" */
    uint64_t value;
    char     ref[NP_BS_MAX_REF];         /* file:0xOFFSET 回跳 */
} np_dc6_symbol_t;

/* 一个模块候选（L3 假设） */
typedef struct {
    int          index;                  /* 模块候选序号（0-based） */
    char         name[NP_DC6_MAX_NAME];  /* 模块候选名（来自成员公共前缀/地址，非事实） */
    np_dc6_cluster_t cluster;
    int          conf;                   /* 0..100 启发式置信度 */
    bool         candidate;              /* 恒 true：候选·未确认 */
    bool         from_ai;                /* 用途摘要是否来自注入 AI */
    char         purpose[NP_DC6_MAX_SUMMARY]; /* 整体用途摘要（候选/假设） */
    int          nmembers;
    np_dc6_member_t members[NP_DC6_MAX_FUNCS];
    int          nedges;
    np_dc6_edge_t  edges[NP_DC6_MAX_EDGES];
    int          nsymbols;
    np_dc6_symbol_t symbols[NP_DC6_MAX_SYMBOLS];
    int          ngaps;
    char         gaps[NP_DC6_MAX_GAPS][NP_DC6_MAX_GAP]; /* 已知缺口 */
} np_dc6_module_t;

/* DC6 结果（含 provenance） */
typedef struct {
    char     source[200];               /* 来源二进制/协议文件名 */
    char     algorithm[120];            /* 聚类算法与参数说明 */
    bool     truncated;                 /* 输入被截断（funcs/symbols 超限） */
    bool     ai_used;                   /* 是否使用注入 AI 后端 */
    int      nmodules;
    np_dc6_module_t modules[NP_DC6_MAX_MODULES];
    char     note[NP_DC6_MAX_SUMMARY];   /* 诚实边界声明 */
} np_dc6_result_t;

/* 注入式 AI 后端：输入模块上下文包（只含函数名/边/符号，不含二进制字节），
 * 输出该模块整体用途摘要候选文本。返回 false 表示后端不可用（fail-closed：
 * 保留内置保守摘要，不动候选状态）。UI 应以剪贴板回填安全实现，不联网/spawn。 */
typedef bool (*np_dc6_summarize_fn)(const char *module_context,
                                    char *out, size_t cap, void *user);

/* 从 CFG + 符号摘要做多函数聚类与依赖图分析（只读，纯本地）。
 *  - graph：R3 的 CFG（函数列表 + CALL 边）；
 *  - bs：R4 符号摘要（可为 NULL，则无全局/导入摘要）；
 *  - known_func_names：可选的 DC1/DC2 函数名数组（命名线索，可为 NULL）；
 *  - summarize：可选 AI 用途摘要回调（可为 NULL）；user 透传；
 * 返回写入 out 的模块数（>=0），NP_DC6_ERR_* 为负。 */
np_dc6_status_t np_dc6_analyze(const np_cfg_graph_t *graph,
                               const np_bs_result_t *bs,
                               const char *const *known_func_names, int nknown,
                               np_dc6_summarize_fn summarize, void *user,
                               const char *source,
                               np_dc6_result_t *out);

/* 为单个模块构造 AI 上下文包（函数名/成员地址/调用边/符号，无二进制字节）。
 * 返回写入字节数，-1 表示参数/容量不足。 */
int np_dc6_build_module_context(const np_dc6_result_t *r, int module_index,
                                char *out, size_t cap);

/* 把注入 AI 回填的用途摘要写入指定模块（清洗不可信输出 + 置 from_ai）。
 * 摘要为空/参数错时保持原值并返回 NP_DC6_ERR_ARG。 */
np_dc6_status_t np_dc6_apply_summary(np_dc6_result_t *r, int module_index,
                                     const char *ai_text);

/* 按函数名/模块序号找到成员并给出回跳锚点（CFG insn 范围 + 地址）。
 * 找不到返回 false；found_insn/found_addr 可为 NULL。 */
bool np_dc6_find_member(const np_dc6_result_t *r, const char *func_name,
                        size_t *found_insn, uint64_t *found_addr);

/* 渲染 Markdown 模块级报告（provenance、模块候选、调用图、全局/导入、
 * 置信度、已知缺口、回跳锚点、诚实边界）。返回写入字节数，-1 表示参数/容量不足。 */
int np_dc6_render(const np_dc6_result_t *r, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
#endif /* NP_DC6_H */
