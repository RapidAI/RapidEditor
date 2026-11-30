/* np_dc7.h — DC7: 符号与调试信息融合（强证据优先 · 候选·只读）.
 *
 * 文档要求（DC7 · S3 · P2 · 复审版蓝图 L327/L625/L631-634/L644/L853/L862）：
 *  已有符号 / DWARF / PDB 未参与 AI 源码生成，命名冲突难处理。
 *  导入符号表与调试信息作为强证据；AI 命名与已有符号冲突时以已有符号优先；
 *  来源与置信度并列显示。
 *
 * 分级事实原则（蓝图 L631-634）：
 *  - L1 工具推导：已有符号（ELF/PE symtab）、DWARF/PDB 调试名 —— 高，
 *    但依赖工具/版本，标注来源；
 *  - L2 AI 候选：DC1/DC2/DC3 的函数名/类型/signature —— 中，需验证，
 *    显示为「候选·待确认」，<b>冲突时不得覆盖已有符号</b>。
 *
 * 调试信息来源（诚实边界）：本模块<b>不解析 DWARF/PDB 二进制</b>，也不
 * spawn 外部工具。调试名由调用方导入「文本形式」的符号清单（外部工具如
 * nm / objdump / llvm-dwarfdump / llvm-pdbutil 在本地产出后由 UI 粘贴），
 * 每行格式：0xADDR  NAME  [kind]  [source]
 *   - ADDR：16 进制地址（可带 0x，可省略前导零）；
 *   - NAME：符号/函数名（不含空白）；
 *   - kind（可选）：func / var / type / unknown（默认 unknown）；
 *   - source（可选）：dwarf / pdb / sym / external（默认 external）。
 *  示例：0x1000 main func dwarf
 *        0x10A0 g_counter var pdb
 *  无法识别的行忽略并计入 skipped（fail-closed：不臆造符号）。
 *
 * 安全红线 / 诚实边界：
 *  - 只读：不改符号结果/DC1-DC8 结果、不改任何字节/文件；
 *  - 不 spawn、不联网、不硬链外部工具；调试信息只以文本导入；
 *  - <b>命名冲突仲裁：L1 已有符号/DWARF/PDB 恒优先；AI 名字只作为
 *    「候选别名」并列保留，不覆盖、不写回符号表</b>；
 *  - 每条证据带来源 + 置信度 + 回跳地址；来源与置信度并列显示；
 *  - provenance 完整（来源、导入行数、跳过行数、AI 是否参与）；
 *  - 无直接写字节 API；回写二进制由 DC8/A3 Patch Job 负责。
 */
#ifndef NP_DC7_H
#define NP_DC7_H

#include "np_binsummary.h"
#include "np_decomp.h"
#include "np_dc2.h"
#include "np_dc3.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NP_DC7_MAX_ENTRIES   128  /* 融合条目上限（控制结构体积） */
#define NP_DC7_MAX_ALIASES   6    /* 每条目候选别名上限 */
#define NP_DC7_MAX_NAME      96
#define NP_DC7_MAX_SOURCE    120
#define NP_DC7_MAX_CTX       12288
#define NP_DC7_MAX_RENDER    16384

typedef enum {
    NP_DC7_OK = 0,
    NP_DC7_ERR_ARG,
    NP_DC7_ERR_FULL,
    NP_DC7_ERR_NOEVIDENCE
} np_dc7_status_t;
const char *np_dc7_status_name(np_dc7_status_t s);

/* 证据来源与等级 */
typedef enum {
    NP_DC7_SRC_NONE = 0,
    NP_DC7_SRC_SYMBOL = 1,   /* L1: ELF/PE symtab 已有符号 */
    NP_DC7_SRC_DWARF = 2,    /* L1: DWARF 调试名（文本导入） */
    NP_DC7_SRC_PDB = 3,      /* L1: PDB 调试名（文本导入） */
    NP_DC7_SRC_EXTERNAL = 4, /* L1: 其它外部工具导入名（文本） */
    NP_DC7_SRC_AI_DC1 = 10,  /* L2: DC1 伪代码函数名 */
    NP_DC7_SRC_AI_DC2 = 11,  /* L2: DC2 候选源码函数名 */
    NP_DC7_SRC_AI_DC3 = 12,  /* L2: DC3 类型/签名推断 */
    NP_DC7_SRC_AI_CUSTOM = 13 /* L2: 注入 AI 回调提供的候选名 */
} np_dc7_source_t;
const char *np_dc7_source_name(np_dc7_source_t s);
bool np_dc7_source_is_strong(np_dc7_source_t s); /* L1 => true */

/* 单条证据（来源 + 置信度 + 回跳地址） */
typedef struct {
    np_dc7_source_t source;
    char     name[NP_DC7_MAX_NAME];
    uint64_t addr;
    int      conf;            /* 0..100：L1 高（85-95），L2 候选低（30-60） */
    char     detail[120];     /* 类型/来源细节（如 "STT_FUNC" / "candidate"） */
    bool     candidate;       /* L1=false（工具结论）；L2=true（候选） */
} np_dc7_evidence_t;

/* 一个融合条目（按地址归并的证据链 + 仲裁结果） */
typedef struct {
    uint64_t addr;
    char     chosen_name[NP_DC7_MAX_NAME];  /* 仲裁后的名字（L1 优先） */
    np_dc7_source_t chosen_source;          /* 胜出证据来源 */
    int      chosen_conf;
    bool     conflict;                      /* 是否存在命名冲突 */
    int     nevidence;
    np_dc7_evidence_t ev[NP_DC7_MAX_ALIASES]; /* 全部证据（含 L2 别名，并列显示） */
} np_dc7_entry_t;

/* DC7 融合结果（含 provenance） */
typedef struct {
    char     source[NP_DC7_MAX_SOURCE];  /* 来源二进制/协议文件名 */
    int      nentries;
    np_dc7_entry_t entries[NP_DC7_MAX_ENTRIES];
    int      nconflicts;                 /* 存在命名冲突的条目数 */
    int      nimported;                  /* 成功导入的调试名行数 */
    int      nskipped;                   /* 忽略的调试名行数 */
    bool     ai_used;                    /* 是否注入了 AI 候选名 */
    bool     truncated;                  /* 条目/证据被截断 */
    char     note[256];                  /* 诚实边界声明 */
} np_dc7_result_t;

/* 注入式 AI 候选名后端：输入融合上下文（只含地址/已有名/证据，不含二进制
 * 字节），输出「候选名 + 置信度」文本行（格式同调试名导入，source 可写 ai）。
 * 返回 false 表示不可用（fail-closed：忽略，不影响 L1 仲裁）。UI 应以剪贴板
 * 回填安全实现，不联网/spawn。 */
typedef bool (*np_dc7_name_fn)(const char *context, char *out, size_t cap, void *user);

/* 主融合入口（只读，纯本地）：
 *  - bs：R4 符号摘要（可为 NULL，则无 L1 符号证据）；
 *  - debug_text：文本导入的调试名清单（可为 NULL/空，格式见文件头）；
 *  - dc / dc2 / dc3：AI 候选名来源（均可为 NULL）；
 *  - name_fn：可选注入 AI 候选名回调（可为 NULL）；user 透传；
 *  - source：来源标记；out：融合结果。
 * 命名冲突：L1（symbol/dwarf/pdb/external）恒胜出；同等级时按
 *   PDB > DWARF > symbol > external 的优先序（调试信息更具体）；
 *   L2 仅作候选别名并列保留。返回状态。 */
np_dc7_status_t np_dc7_fuse(const np_bs_result_t *bs,
                            const char *debug_text,
                            const np_dc_result_t *dc,
                            const np_dc2_result_t *dc2,
                            const np_dc3_result_t *dc3,
                            np_dc7_name_fn name_fn, void *user,
                            const char *source,
                            np_dc7_result_t *out);

/* 为注入 AI 后端构造上下文包（地址 + 已有名 + 证据摘要，无二进制字节）。
 * 返回写入字节数，-1 表示参数/容量不足。 */
int np_dc7_build_context(const np_dc7_result_t *r, char *out, size_t cap);

/* 解析注入 AI 回填的候选名清单（格式同调试名文本），作为 L2 别名并入结果。
 * 不覆盖任何 L1 chosen_name（fail-closed）。返回并入条目数，-1 表示参数错。 */
int np_dc7_apply_ai_names(np_dc7_result_t *r, const char *ai_text);

/* 按地址查找融合条目（回跳锚点）；找不到返回 NULL。 */
const np_dc7_entry_t *np_dc7_entry_for_addr(const np_dc7_result_t *r, uint64_t addr);

/* 按名字查找（chosen_name 或任一别名命中），返回条目；找不到 NULL。 */
const np_dc7_entry_t *np_dc7_entry_for_name(const np_dc7_result_t *r, const char *name);

/* 渲染 Markdown 报告（provenance、逐条目来源/置信度并列、命名冲突、
 * 仲裁说明、诚实边界）。返回写入字节数，-1 表示参数/容量不足。 */
int np_dc7_render(const np_dc7_result_t *r, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
#endif /* NP_DC7_H */
