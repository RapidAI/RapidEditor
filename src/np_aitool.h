/* np_aitool.h — T6: AI 工具选择与计划卡（AI 决策层 · 候选·只读）.
 *
 * 文档要求（T6 · S1 · P0 · 复审版蓝图 L333/L108/L187/L411-412/L429-430）：
 *  「AI 依据任务与架构选工具链；cui_plan_step 展示『将自动安装 X 并调用 Y』，
 *    后台执行；除首次总授权外不逐步询问」。
 * 零触达原则（L187）：工具链是运行时依赖，不是用户作业；用户只做一次总授权。
 * 硬要求：白名单源、哈希/签名校验、隔离目录、版本固定与可回滚——本模块
 *   不执行安装，只做「选择 + 计划」，实际执行由 T3/T4/T7 的既有 API 负责。
 *
 * 与现有模块的关系（不重复造轮子）：
 *  - np_ti_pick（T7）已按 purpose/arch 用规则挑选层（bundled/installed/system/
 *    offline-hint）；本模块在其之上加「AI 决策 + 理由/来源/置信度 + 授权门禁
 *    + 计划步骤」，不替代 np_ti_pick。
 *  - np_gapdetect（X5）已有 auto_install 总开关语义；本模块自带等价的授权
 *    输入（total_granted），UI 可取自策略，模型层保持独立可单测。
 *
 * 安全红线 / 诚实边界：
 *  - 候选·只读：不下载、不安装、不改系统、不执行任何命令；
 *  - 不 spawn、不联网；AI 决策经注入回调提供（UI 应以剪贴板回填实现）；
 *  - fail-closed：无规则候选 / 无总授权 / AI 决策无效时，明确拒绝或降级，
 *    不静默执行、不假装已授权；
 *  - 工具必须来自调用方提供的白名单候选（tool_id 逐项校验，AI 不得引入
 *    白名单外的工具）；
 *  - provenance 完整（任务/架构/平台/候选数/AI 是否参与/授权状态/来源）；
 *  - 步骤状态值对齐 NP_PLAN_*（np_plancard.h），UI 可直接展示。
 */
#ifndef NP_AITOOL_H
#define NP_AITOOL_H

#include "np_toolchain.h"    /* np_platform_t / np_arch_t */
#include "np_toolinstall.h"  /* np_ti_pick_t / np_ti_tier_t */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NP_AT_MAX_CANDIDATES  12
#define NP_AT_MAX_STEPS       8
#define NP_AT_MAX_TOOLS       8
#define NP_AT_MAX_NAME        96
#define NP_AT_MAX_REASON      192
#define NP_AT_MAX_SOURCE      120
#define NP_AT_MAX_CTX         12288
#define NP_AT_MAX_RENDER      16384

/* 步骤状态值：与 np_plancard.h 的 NP_PLAN_* / cui_task_status 对齐，
 * 但在此独立定义以免模型层依赖 plancard UI（UI 可直接 cast）。 */
#define NP_AT_PLAN_PENDING  0
#define NP_AT_PLAN_RUNNING  1
#define NP_AT_PLAN_DONE     2
#define NP_AT_PLAN_FAILED   3
#define NP_AT_PLAN_SKIPPED  4

typedef enum {
    NP_AT_OK = 0,
    NP_AT_ERR_ARG,
    NP_AT_ERR_FULL,
    NP_AT_ERR_NOCAND,      /* 无可用候选工具（fail-closed） */
    NP_AT_ERR_NOGRANT      /* 未获首次总授权（fail-closed） */
} np_aitool_status_t;
const char *np_aitool_status_name(np_aitool_status_t s);

/* AI 决策来源（可追溯） */
typedef enum {
    NP_AT_SRC_NONE = 0,
    NP_AT_SRC_RULE = 1,    /* np_ti_pick 规则挑选（T7） */
    NP_AT_SRC_AI = 2       /* 注入式 AI 回调决策（候选，需人工确认） */
} np_aitool_source_t;
const char *np_aitool_source_name(np_aitool_source_t s);

/* 候选工具项（调用方从白名单构造；tool_id 必须属于白名单）
 * need_install=true 表示尚未安装，计划需含「将自动安装 X」步骤。 */
typedef struct {
    char          tool_id[48];
    np_ti_tier_t  tier;
    bool          need_install;   /* 是否需自动安装 */
    bool          arch_ok;        /* 是否支持目标架构 */
    char          detail[160];    /* 白名单来源/版本/说明 */
} np_aitool_candidate_t;

typedef struct {
    int n;
    np_aitool_candidate_t items[NP_AT_MAX_CANDIDATES];
} np_aitool_candidates_t;

void np_aitool_candidates_init(np_aitool_candidates_t *c);
np_aitool_status_t np_aitool_candidates_add(np_aitool_candidates_t *c,
                                            const char *tool_id, np_ti_tier_t tier,
                                            bool need_install, bool arch_ok,
                                            const char *detail);

/* 计划步骤（状态值 = NP_PLAN_*；title/detail 可直接喂 cui_plan_step）。
 * action 仅为标记，不执行：0=检查/授权 1=安装 2=调用 3=降级提示。 */
typedef struct {
    char  title[NP_AT_MAX_NAME];
    char  detail[NP_AT_MAX_REASON];
    int   status;       /* NP_PLAN_* */
    int   action;       /* 0..3，见上 */
} np_aitool_step_t;

/* 工具选择决策结果 */
typedef struct {
    char     purpose[48];           /* 任务目的（disasm/decompile/...） */
    np_arch_t arch;                 /* 目标架构 */
    char     source[NP_AT_MAX_SOURCE]; /* 来源标记（协议/调用方） */
    char     chosen_tool[48];        /* 选中工具 id（必属白名单候选） */
    np_ti_tier_t chosen_tier;        /* 选中层 */
    np_aitool_source_t source_kind;  /* RULE 或 AI */
    char     reason[NP_AT_MAX_REASON]; /* 选择理由（来自规则或 AI） */
    int      conf;                    /* 置信度 0..100（启发式） */
    bool     candidate;              /* 恒 true：候选·待确认 */
    bool     ai_used;                /* AI 回调是否参与并产出有效决策 */
    bool     ai_rejected;            /* AI 决策无效/白名单外被拒（fail-closed） */
    bool     total_granted;          /* 本次是否已有总授权 */
    bool     needs_grant;            /* 是否仍需首次总授权（未授权时 true） */
    bool     truncated;
    int      nsteps;
    np_aitool_step_t steps[NP_AT_MAX_STEPS];
    char     note[256];              /* 诚实边界声明 */
} np_aitool_plan_t;

/* 注入式 AI 决策回调：输入上下文（任务/架构/平台能力/候选工具清单，无二进制
 * 字节），把决策写入 out（有界），格式：tool_id | reason | conf(0-100)。
 * 返回 true 表示产出有效文本；false 表示不可用（fail-closed 退回规则选择）。
 * UI 应以剪贴板回填安全实现，不联网/spawn。 */
typedef bool (*np_aitool_decide_fn)(const char *context, char *out, size_t cap,
                                    void *user);

/* 主决策入口（只读、纯本地）：
 *  - plat：平台能力矩阵（np_toolchain_probe 产出）；
 *  - purpose：任务目的；need_arch：目标架构；
 *  - cands：白名单候选工具（调用方从白名单构造）；
 *  - rule：np_ti_pick 的规则挑选结果（可为 NULL，则按 cands 首项兜底）；
 *  - total_granted：是否已有首次总授权；未授权时生成授权步骤且不标记可执行；
 *  - decide_fn/user：可选 AI 决策回调；
 *  - source：来源标记；out：计划结果。
 * 返回状态；任何 fail-closed 情形都在 out.note 与 steps 中显式标注。 */
np_aitool_status_t np_aitool_decide(const np_platform_t *plat,
                                    const char *purpose, np_arch_t need_arch,
                                    const np_aitool_candidates_t *cands,
                                    const np_ti_pick_t *rule,
                                    bool total_granted,
                                    np_aitool_decide_fn decide_fn, void *user,
                                    const char *source,
                                    np_aitool_plan_t *out);

/* 从 AI 回填文本解析决策并应用（格式 tool_id | reason | conf）。
 * 成功返回 true；tool_id 不在白名单候选 / 格式非法 → 返回 false（fail-closed，
 * 不改 out）。供 UI 剪贴板回填直接调用。 */
bool np_aitool_apply_ai(np_aitool_plan_t *out,
                        const np_aitool_candidates_t *cands,
                        const char *ai_text);

/* 为注入 AI 构造上下文（任务/架构/平台能力/候选工具，无二进制字节）。 */
int np_aitool_build_context(const np_platform_t *plat, const char *purpose,
                            np_arch_t need_arch,
                            const np_aitool_candidates_t *cands,
                            const np_ti_pick_t *rule,
                            char *out, size_t cap);

/* 渲染 Markdown 报告（provenance、决策、理由/来源/置信度、计划步骤、诚实边界）。 */
int np_aitool_render(const np_aitool_plan_t *p, char *out, size_t cap);

/* 该计划是否可执行（已授权 + 有选中工具 + 无未满足阻塞）。 */
bool np_aitool_executable(const np_aitool_plan_t *p);

#ifdef __cplusplus
}
#endif
#endif /* NP_AITOOL_H */
