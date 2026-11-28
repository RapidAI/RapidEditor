/* np_dc5.h — DC5: V0–V3 分级等价验证门面（候选·未验证）.
 *
 * 文档要求（DC5 · S2 · P0 · 硬门禁，复审版蓝图 L324/L650-657/L861/L869）：
 *  AI 生成的源码可能看起来对、实际语义不同；且重编译并非总可行。
 *  V0 重汇编比对字节；V1 重编译比对指令/CFG；V2 隔离模拟/差分行为测试；
 *  V3 人工审查 + 已知缺口。验证结果是「级别」而非二元通过；未通过不得标「等价」。
 *
 * 本模块是 np_deq（DC9/DC5 分级决策核心）的<b>门面</b>，职责：
 *  1) 把 DC1 原始指令候选 + DC2 候选源码 + offset 映射整理成结构化上下文包，
 *     供外部注入验证器使用（不上传二进制、不在本机执行样本）；
 *  2) 解析注入验证器回填的分级结果文本（V0..V3:PASS/FAIL:detail）；
 *  3) 调用 np_deq_evaluate 做 fail-closed 决策；
 *  4) 渲染带 provenance / 级别 / 「未验证候选」/「不可信」标注的报告。
 *
 * 安全红线 / 诚实边界：
 *  - 只读：不改 DC1/DC2 结果、不覆盖原文件、不写回二进制；
 *  - 不 spawn 进程、不访问网络、不硬链汇编器/编译器/模拟器；
 *    V2 行为测试必须在隔离模拟器中做差分测试，<b>不在本机执行样本</b>（由注入器保证）；
 *  - <b>仅 V0/V1/V2 通过且 golden 匹配才可标「等价候选」；V3 人工审查只标「未验证候选」；
 *    差异未解释标「不可信」</b>（决策在 np_deq 中 fail-closed 执行）；
 *  - 任何候选都不得标为「已还原/等价」，除非 np_deq 判定 EQUIVALENT。
 */
#ifndef NP_DC5_H
#define NP_DC5_H

#include "np_deq.h"
#include "np_decomp.h"
#include "np_dc2.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NP_DC5_MAX_CTX     8192
#define NP_DC5_MAX_RENDER  8192
#define NP_DC5_MAX_NAME    96
#define NP_DC5_MAX_SOURCE  200
#define NP_DC5_MAX_SIG     256
#define NP_DC5_MAX_LINES   16

typedef enum {
    NP_DC5_OK = 0,
    NP_DC5_ERR_ARG,
    NP_DC5_ERR_FULL,
    NP_DC5_ERR_PARSE
} np_dc5_status_t;
const char *np_dc5_status_name(np_dc5_status_t s);

/* 注入验证器回填的单级结果（解析后的文本形式）。 */
typedef struct {
    np_deq_level_t level;
    bool           passed;
    char           detail[256];
} np_dc5_check_t;

/* DC5 门面结果（含 np_deq 决策 + provenance）。 */
typedef struct {
    np_deq_result_t deq;                     /* V0–V3 分级决策 */
    char     source[NP_DC5_MAX_SOURCE];
    char     func_name[NP_DC5_MAX_NAME];
    uint64_t func_addr;
    np_deq_level_t required;
    char     candidate_sig[NP_DC5_MAX_SIG];  /* DC2 候选签名（从 code 首行提取） */
    int      nparsed;                        /* 实际解析出的回填行数 */
    bool     candidate;                      /* 恒 true：候选·未验证 */
} np_dc5_result_t;

/* 构建验证上下文包（只读）：来源、函数、要求级别、DC1 原始指令伪代码、
 * DC2 候选源码（逐行 offset）、各级验证说明与回填格式要求、诚实声明。
 * 不含二进制内容；返回写入字节数，-1 表示参数错或容量不足。 */
int np_dc5_build_context(const np_dc_result_t *dc, const np_dc2_result_t *dc2,
                         np_deq_level_t required, char *out, size_t cap);

/* 解析注入验证器回填文本。每行格式：V0:PASS:detail / V1:FAIL:detail ...
 * （级别也可写 V0_REASSEMBLY / V0 重汇编；PASS/FAIL 大小写不敏感；
 *  detail 为空表示该级差异未解释 → 后续标「不可信」）。忽略无法识别的行；
 * 返回解析出行数（0 表示无有效行，调用方应视为 fail-closed）。 */
int np_dc5_parse_results(const char *text, np_dc5_check_t *out, size_t cap);

/* 用解析出的回填结果做 V0–V3 分级决策（fail-closed，复用 np_deq_evaluate）。
 * golden / candidate_points 可为 NULL（则永不标 EQUIVALENT，诚实边界）。
 * known_gaps 为已知缺口说明（可为 NULL）。 */
np_dc5_status_t np_dc5_verify(const np_dc_result_t *dc, const np_dc2_result_t *dc2,
                              np_deq_level_t required,
                              const np_dc5_check_t *checks, int nchecks,
                              const np_deq_golden_t *golden,
                              const char *const *candidate_points, size_t npoints,
                              const char *known_gaps,
                              np_dc5_result_t *out);

/* 渲染 Markdown（provenance、V0–V3 级别、verdict、「未验证候选/不可信」标注、缺口）。 */
int np_dc5_render(const np_dc5_result_t *r, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
#endif /* NP_DC5_H */
