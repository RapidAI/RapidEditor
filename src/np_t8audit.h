/* np_t8audit.h — T8: 审计、许可与回滚（工具链 · 候选·只读）.
 *
 * 文档要求（T8 · S1 · P1）：自动安装需可追溯、可撤销、许可证合规。
 *  记录下载源/哈希/版本/命令；显示许可证；一键停用或回滚到上一版本；
 *  二进制不上传，仅记录本地元数据。
 *
 * 与现有模块的关系（不重复造轮子）：
 *  - np_toolchain(T1/T2) 白名单提供 id/version/source_url/sha256/license；
 *    np_toolinstall(T3/T4) 提供下载校验与隔离安装；np_aitool(T6) 决策明确
 *    "回滚见 T8"；np_extlife(X12) 已有"来源/哈希/许可证/卸载事务回滚"账本。
 *  - 本模块只补 X12 **没有** 的四件事：① 版本链（同一工具多版本历史 +
 *    当前启用版本）；② 许可证合规分级（未知/GPL 类默认需审查）；
 *    ③ 一键停用（不删文件，只改账本 + 注入回调）；④ 回滚到上一版本的
 *    **候选计划**（先计划、后经审查执行）。不重写 SHA-256、不重写清理事务。
 *
 * 安全红线：
 *  - 账本只记**本地元数据**（源/哈希/版本/命令/许可证），绝不上传二进制、
 *    绝不保存明文密钥；
 *  - 停用与回滚的**实际副作用一律注入回调**（disable_fn/restore_fn），
 *    本模块不删文件、不联网、不 spawn、不改注册表；
 *  - 回滚先出 candidate 计划，apply 时重新校验"当前版本未变"（乐观锁），
 *    不一致返回 ERR_STALE 且**不改账本**；回调失败同样整体不改状态；
 *  - 许可证未知（空）或 BLOCKED 类默认拒绝新增安装（fail-closed）。
 *
 * 诚实边界：本模块只维护审计账本与候选计划；真正的工具停用/版本切换由
 * 注入回调完成，回调是否成功由调用方如实传入。审计事件持久化到 INI，
 * 坏文件拒绝加载且不改原账本。
 */
#ifndef NP_T8AUDIT_H
#define NP_T8AUDIT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NP_T8_MAX_TOOLS     32
#define NP_T8_MAX_VERSIONS  8
#define NP_T8_MAX_ID        48
#define NP_T8_MAX_VER       32
#define NP_T8_MAX_TEXT      200
#define NP_T8_MAX_REF       256
#define NP_T8_MAX_CMD       260
#define NP_T8_MAX_AUDIT     64
#define NP_T8_MAX_STEPS     8
#define NP_T8_MAX_RENDER    16384

/* ---------------- 状态与字符串化 ---------------- */
typedef enum {
    NP_T8_OK = 0,
    NP_T8_ERR_ARG,
    NP_T8_ERR_FULL,
    NP_T8_ERR_NOT_FOUND,
    NP_T8_ERR_DUP,
    NP_T8_ERR_DENIED,        /* 许可证 BLOCKED/UNKNOWN 拒绝安装 */
    NP_T8_ERR_STALE,         /* 回滚计划与当前账本不一致 */
    NP_T8_ERR_IO
} np_t8_status_t;
const char *np_t8_status_name(np_t8_status_t s);

/* 工具启用状态 */
typedef enum {
    NP_T8_ENABLED = 0,
    NP_T8_DISABLED,
    NP_T8_ROLLED_BACK
} np_t8_state_t;
const char *np_t8_state_name(np_t8_state_t s);

/* 许可证合规等级（由 np_t8_check_license 判定） */
typedef enum {
    NP_T8_LIC_OK = 0,        /* MIT / BSD / Apache 等宽松许可 */
    NP_T8_LIC_REVIEW,        /* GPL/LGPL/AGPL 等需人工审查 */
    NP_T8_LIC_BLOCKED,       /* 明确禁止（如 SSPL / 商业闭源未授权） */
    NP_T8_LIC_UNKNOWN        /* 空/未知 —— 默认需审查 */
} np_t8_license_t;
const char *np_t8_license_name(np_t8_license_t l);

/* ---------------- 数据结构（全部定长，无堆） ---------------- */
/* 一个已安装版本（审计元数据） */
typedef struct {
    char            version[NP_T8_MAX_VER];
    char            source[NP_T8_MAX_REF];      /* 下载源 URL / 本地路径 */
    char            sha256[65];                 /* 期望/实测哈希 hex */
    char            license[NP_T8_MAX_TEXT];
    char            install_cmd[NP_T8_MAX_CMD]; /* 安装命令（不含密钥） */
    char            timestamp[40];              /* 注入时钟 */
    np_t8_license_t license_level;
    bool            candidate;                  /* true=来自 AI/外部声明，非白名单核实 */
} np_t8_version_t;

/* 一个工具的版本链 */
typedef struct {
    char            id[NP_T8_MAX_ID];
    int             n;                              /* 版本数 */
    np_t8_version_t versions[NP_T8_MAX_VERSIONS];   /* [0] 最早，[n-1] 最新 */
    int             current;                        /* 当前启用版本下标，-1=未启用 */
    np_t8_state_t   state;
} np_t8_tool_t;

/* 审计事件（环形缓冲） */
typedef struct {
    char action[32];
    char tool[NP_T8_MAX_ID];
    char detail[NP_T8_MAX_TEXT];
    char timestamp[40];
} np_t8_audit_t;

/* 账本 */
typedef struct {
    int             n;
    np_t8_tool_t    tools[NP_T8_MAX_TOOLS];
    np_t8_audit_t   audit[NP_T8_MAX_AUDIT];
    int             naudit;
    int             audit_head;
    char            source[NP_T8_MAX_REF];          /* provenance：账本来源标记 */
} np_t8_ledger_t;

/* 回滚候选计划（先 plan 后 apply，executable 表示"存在上一版本"） */
typedef struct {
    char    tool[NP_T8_MAX_ID];
    char    from_version[NP_T8_MAX_VER];
    char    to_version[NP_T8_MAX_VER];
    char    reason[NP_T8_MAX_TEXT];
    char    provenance[NP_T8_MAX_REF];      /* 账本来源 */
    int     from_index;                     /* 计划生成时的当前版本下标（乐观锁） */
    int     nsteps;
    char    steps[NP_T8_MAX_STEPS][NP_T8_MAX_TEXT];
    bool    candidate;
    bool    executable;                     /* 有上一版本且工具存在 */
} np_t8_rollback_t;

/* ---------------- 回调（注入副作用） ---------------- */
/* 注入时钟：写可读时间戳到 buf；NULL 时内部用 "unknown"。 */
typedef void (*np_t8_clock_fn)(char *buf, size_t cap, void *user);
/* 工具副作用回调：对 tool_id/version 执行停用或恢复；返回 true 成功。
 * 本模块不实现任何真实文件/进程操作。 */
typedef bool (*np_t8_tool_fn)(const char *tool_id, const char *version, void *user);

/* ---------------- API ---------------- */
void np_t8_init(np_t8_ledger_t *l, const char *source);

/* 许可证合规判定（子串匹配，大小写不敏感；空→UNKNOWN）。 */
np_t8_license_t np_t8_check_license(const char *license);

/* 记录一次安装/升级版本（形成版本链）。BLOCKED/UNKNOWN 许可 -> ERR_DENIED；
 * 同 tool+version 重复 -> ERR_DUP；版本链满 -> ERR_FULL。
 * 成功时 license_level 自动判定，candidate 取自 v->candidate。 */
np_t8_status_t np_t8_add_version(np_t8_ledger_t *l, const char *tool_id,
                                 const np_t8_version_t *v,
                                 np_t8_clock_fn clock, void *user);

/* 是否已安装/启用某工具（只读查询）。 */
const np_t8_tool_t *np_t8_find(const np_t8_ledger_t *l, const char *tool_id);

/* 当前启用的版本字符串；未启用/无版本返回 NULL（只读）。 */
const char *np_t8_current_version(const np_t8_ledger_t *l, const char *tool_id);

/* 一键停用：改账本 state=DISABLED 并调用注入 disable_fn。
 * 回调失败 -> 状态不变，返回 ERR_IO；未注入回调 -> 仅改账本（不伪造外部生效）。 */
np_t8_status_t np_t8_disable(np_t8_ledger_t *l, const char *tool_id,
                             np_t8_tool_fn disable_fn, void *user,
                             bool *external_applied);

/* 生成"回滚到上一版本"的候选计划（不执行、不改账本）。
 * 无上一版本 -> executable=false 但返回 OK（计划仍可读，说明不可回滚）。 */
np_t8_status_t np_t8_plan_rollback(const np_t8_ledger_t *l, const char *tool_id,
                                   np_t8_rollback_t *out);

/* 执行候选计划：校验 from_index 与当前账本一致（否则 ERR_STALE），
 * 调用注入 restore_fn 成功后整体提交（current 回退、state=ROLLED_BACK、
 * 追加审计）。回调失败 -> 账本不变，返回 ERR_IO。 */
np_t8_status_t np_t8_apply_rollback(np_t8_ledger_t *l,
                                    const np_t8_rollback_t *plan,
                                    np_t8_tool_fn restore_fn, void *user,
                                    bool *external_applied);

/* 审计环形缓冲读取（i=0 最旧；只读）。 */
int np_t8_audit_count(const np_t8_ledger_t *l);
const np_t8_audit_t *np_t8_audit_at(const np_t8_ledger_t *l, int i);

/* 账本持久化（key=value + | 分隔，坏文件拒绝加载且不改 l）。 */
np_t8_status_t np_t8_save(const np_t8_ledger_t *l, const char *path);
np_t8_status_t np_t8_load(np_t8_ledger_t *l, const char *path);

/* 渲染 Markdown 审计报告（含 provenance、许可等级、审计与诚实边界）。 */
int np_t8_render(const np_t8_ledger_t *l, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
#endif /* NP_T8AUDIT_H */
