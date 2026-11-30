/* np_r7ext.h — R7: 深度分析器扩展（DC1 的扩展项 · 共用桥接层 · 候选·只读）.
 *
 * 文档要求（R7 · S3 · P2 · 复审版蓝图 L309/L119/L831/L994）：
 *  「基础桥接之外还需更多分析器与导入格式」；
 *  「与 DC1 共用同一桥接层；只负责扩展后端、符号/伪代码导入格式与
 *    能力协商，不再单独建设一套桥接」。
 * 职责重叠裁决（L119）：R7 与 DC1 都写外部分析器桥接 → R7 改为 DC1 的
 *  扩展项，不另建进程管理/命令拼装/回调协议。
 *
 * 因此本模块只做三件事（全部 UI-free、纯本地、只读）：
 *  1) 后端扩展注册表：在 DC1 的 np_dc_backend_t 之上附加「能力位、版本、
 *     基准置信度、诚实边界说明」，可注册更多外部分析器（Ghidra/rizin/
 *     retdec/custom 及自定义名）。执行仍走 DC1 的 np_dc_backend_fn 回调，
 *     本模块不 spawn、不联网、不硬链任何工具。
 *  2) 符号/伪代码导入格式解析：把外部分析器产出的文本（本地生成后由 UI
 *     粘贴）解析为统一的函数候选结构，逐行复用 DC1 的 @0x offset 锚点约定，
 *     可向下回跳指令/字节。无法识别的行计入 skipped（fail-closed 不臆造）。
 *  3) 能力协商：给定任务所需能力位与已注册后端，选出覆盖最多且置信度最高
 *     的后端；缺能力时 fail-closed 明确标注，不静默降级、不假装支持。
 *
 * 导入文本格式（通用、宽松，兼容 Ghidra/rizin/objdump 文本导出习惯）：
 *   注释/空行： 以 '#' 或 ';' 开头的行忽略（计入 skipped）
 *   函数头：    func NAME @0xADDR        （推荐，ADDR 为十六进制虚拟地址）
 *               0xADDR NAME               （兼容 nm/objdump 风格）
 *   伪代码行：  @0xOFF <text>             （OFF 为十六进制字节偏移，回跳锚点）
 *               @off:0xOFF <text>         （DC1 同款锚点写法）
 *               <text>                    （无锚点行，offset=SIZE_MAX）
 *   其中 NAME 不含空白；ADDR/OFF 必须是合法十六进制（strtoull + endptr 校验，
 *   拒绝 "garbage" 被误解析为 0）。行内控制字符清洗后写入，超长截断标注。
 *
 * 安全红线 / 诚实边界：
 *  - 只读：不改 DC1–DC8 结果、不改任何字节/文件；
 *  - 不 spawn、不联网；后端执行由调用方经 DC1 的 np_dc_backend_fn 注入，
 *    导入文本由调用方本地提供；
 *  - 所有结果为「候选·待确认」（candidate 恒 true），conf 为启发式置信度，
 *    不是等价性结论；L3 模块/语义假设仍需人工确认；
 *  - provenance 完整（后端名、来源、导入/跳过行数、能力协商结果）；
 *  - 无直接写字节 API；回写二进制由 DC8/A3 Patch Job 负责。
 */
#ifndef NP_R7EXT_H
#define NP_R7EXT_H

#include "np_decomp.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NP_R7_MAX_BACKENDS   16   /* 注册后端上限（控制结构体积） */
#define NP_R7_MAX_FUNCS      32   /* 单次导入函数上限 */
#define NP_R7_MAX_LINES      16   /* 每函数保留伪代码行上限 */
#define NP_R7_MAX_NAME       96
#define NP_R7_MAX_SOURCE     120
#define NP_R7_MAX_LINE       200
#define NP_R7_MAX_CTX        12288
#define NP_R7_MAX_RENDER     16384

/* 能力位（可组合，uint32_t 位掩码）。与 DC1 桥接层能力对齐，扩展项只增不改。 */
#define NP_R7_CAP_PSEUDOCODE  (1u << 0)  /* 能产出接近 C 的伪代码 */
#define NP_R7_CAP_SYMBOLS     (1u << 1)  /* 能产出函数/符号名 */
#define NP_R7_CAP_IMPORTS     (1u << 2)  /* 能产出导入表/外部符号 */
#define NP_R7_CAP_DEBUG       (1u << 3)  /* 能消费 DWARF/PDB 调试名（文本） */
#define NP_R7_CAP_OFFSETMAP   (1u << 4)  /* 能给出伪代码行→字节 offset 映射 */
#define NP_R7_CAP_ARCH_LOONG  (1u << 5)  /* 支持龙芯 LoongArch（需 v6/兼容降级） */
#define NP_R7_CAP_LOCALONLY   (1u << 6)  /* 纯本地运行，不上传二进制 */

typedef enum {
    NP_R7_OK = 0,
    NP_R7_ERR_ARG,
    NP_R7_ERR_FULL,
    NP_R7_ERR_NOBACKEND,   /* 无已注册后端 */
    NP_R7_ERR_NOMATCH      /* 能力协商失败：无后端满足所需能力（fail-closed） */
} np_r7_status_t;
const char *np_r7_status_name(np_r7_status_t s);

/* ---- 1) 后端扩展注册（复用 DC1 的 np_dc_backend_t，不另建枚举） ---- */
typedef struct {
    char            name[64];        /* 显示/匹配名（如 "Ghidra-headless"/"rizin"） */
    np_dc_backend_t backend;         /* DC1 后端枚举（自定义后端用 NP_DC_CUSTOM） */
    uint32_t        caps;            /* 能力位组合 */
    char            version[32];     /* 版本探测文本（外部提供，未探测则空） */
    int             conf;            /* 基准置信度 0..100（启发式，非等价结论） */
    char            note[120];       /* 诚实边界（如「需 JDK」「v5 无 LoongArch」） */
} np_r7_backend_t;

typedef struct {
    int n;
    np_r7_backend_t items[NP_R7_MAX_BACKENDS];
} np_r7_registry_t;

void np_r7_registry_init(np_r7_registry_t *reg);
/* 注册/更新一个后端描述（按 name 去重）。返回 OK / ERR_ARG / ERR_FULL。 */
np_r7_status_t np_r7_register(np_r7_registry_t *reg, const char *name,
                              np_dc_backend_t backend, uint32_t caps,
                              const char *version, int conf, const char *note);

const char *np_r7_cap_name(uint32_t cap);   /* 单个能力位名；多组合返回 "?" */
int np_r7_caps_text(uint32_t caps, char *out, size_t cap); /* 能力位列表文本 */

/* ---- 2) 能力协商 ---- */
typedef struct {
    uint32_t        required;       /* 任务所需能力位 */
    uint32_t        matched;        /* 选中后端实际覆盖的能力位 */
    uint32_t        missing;        /* 未覆盖的能力位（fail-closed 标注） */
    int             chosen_index;   /* 选中后端下标；-1 表示无匹配 */
    int             conf;           /* 选中后端基准置信度 */
    bool            ok;             /* 是否完全满足（missing==0 且有后端） */
} np_r7_negotiation_t;

/* 按 required 选覆盖最多、置信度最高的后端；无后端/无覆盖返回
 * NP_R7_ERR_NOBACKEND / NP_R7_ERR_NOMATCH 并填 chosen_index=-1（fail-closed）。 */
np_r7_status_t np_r7_negotiate(const np_r7_registry_t *reg, uint32_t required,
                               np_r7_negotiation_t *out);

/* 把协商结果映射到 DC1 后端枚举，供调用方复用 np_dc_generate_external
 * 的同一桥接执行（本模块不执行命令）。返回 NP_DC_CUSTOM 表示自定义后端。 */
np_dc_backend_t np_r7_dc_backend_for(const np_r7_registry_t *reg,
                                     const np_r7_negotiation_t *neg);

/* ---- 3) 符号/伪代码导入格式解析 ---- */
typedef struct {
    size_t   offset;          /* 字节偏移；SIZE_MAX=无锚点 */
    uint64_t addr;            /* 虚拟地址（函数头给出，行锚点沿用） */
    char     text[NP_R7_MAX_LINE];
} np_r7_line_t;

typedef struct {
    char     name[NP_R7_MAX_NAME];
    uint64_t addr;
    int      nlines;
    np_r7_line_t lines[NP_R7_MAX_LINES];
    bool     truncated;       /* 该函数的行被截断 */
} np_r7_func_t;

typedef struct {
    char     source[NP_R7_MAX_SOURCE];     /* 来源标记（后端/协议文件名） */
    char     backend[64];                   /* 产出该文本的后端名 */
    int      nfuncs;
    np_r7_func_t funcs[NP_R7_MAX_FUNCS];
    int      nlines_total;                  /* 导入的伪代码行总数 */
    int      nskipped;                      /* 忽略/无法识别的行数 */
    bool     truncated;                     /* 函数数溢出 */
    bool     candidate;                     /* 恒 true */
    char     note[256];                     /* 诚实边界声明 */
} np_r7_result_t;

/* 解析导入文本（纯本地、只读）。backend_name 为产出文本的后端显示名。 */
np_r7_status_t np_r7_import(const char *text, const char *backend_name,
                            const char *source, np_r7_result_t *out);

/* 为注入后端构造上下文包（只含函数名/地址/所需能力，不含二进制字节）。 */
int np_r7_build_context(const np_r7_registry_t *reg,
                        const np_r7_negotiation_t *neg,
                        const np_r7_result_t *r, char *out, size_t cap);

/* 渲染 Markdown 报告（provenance、后端能力、协商结果、导入函数、诚实边界）。 */
int np_r7_render(const np_r7_registry_t *reg, const np_r7_negotiation_t *neg,
                 const np_r7_result_t *r, char *out, size_t cap);

/* 按地址/名字查找导入函数（回跳锚点）；找不到返回 NULL。 */
const np_r7_func_t *np_r7_func_for_addr(const np_r7_result_t *r, uint64_t addr);
const np_r7_func_t *np_r7_func_for_name(const np_r7_result_t *r, const char *name);

#ifdef __cplusplus
}
#endif
#endif /* NP_R7EXT_H */
