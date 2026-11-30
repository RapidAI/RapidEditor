/* np_agent.h — C2: 本地 Agent 会话化（会话编排层 · 候选·只读）.
 *
 * 文档要求（C2 · S2 · P0 · 复审版蓝图）：
 *  「本地 CLI 仍是一次性命令模板，无法多轮、无法回读文件变更；
 *    np_ai_exec_cancel + 会话目录 + 文件写入白名单；流式输出与工具步骤」。
 *
 * 与现有模块的关系（不重复造轮子）：
 *  - np_ai_exec_cancel / np_ai_exec_stream（np_ai.h）已有进程取消 + 流式
 *    回调；本模块不 spawn，只编排「多轮上下文 + 写门禁 + 变更回读」，
 *    实际执行仍由 UI 侧调既有 CLI/LLM worker。
 *  - np_ai_start 的 ai_prev 已做会话内多轮；本模块把多轮显式化为消息序列
 *    并支持会话目录持久化（ai_hist 是内存态、重启即丢）。
 *  - np_sandbox（np_sb_check_write）/ np_filesafety（np_fs_decide）已有
 *    写门禁策略；本模块在本地实现等价 fail-closed 判定，模型层不链接它们
 *    （保持纯 C99 可单测），UI 可用真实策略覆盖或并列展示。
 *  - np_plancard 的 NP_PLAN_* 步骤状态值：工具步骤状态与其对齐，可直接展示。
 *
 * 安全红线 / 诚实边界：
 *  - 候选·只读：本模块不下载、不联网、不 spawn、不直接写任何用户文件；
 *    只维护会话内存态 + 可选的会话快照（由调用方给路径）；
 *  - 文件写入一律是「待审查写请求」：必须经白名单门禁 + base_revision
 *    乐观锁，通过后仍标 candidate=true，落盘须走现有补丁审查链路；
 *  - 取消/超时：设 cancel 标志即 fail-closed 停止接收后续流式块；
 *  - provenance 完整：后端/模型/轮次/写请求数/拒绝数/取消态；
 *  - 所有路径校验 fail-closed：绝对路径 / 盘符 / ".." 穿越 / 空白名单拒绝；
 *  - 流式块有界截断，标记 truncated，不无限增长。
 */
#ifndef NP_AGENT_H
#define NP_AGENT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NP_AG_MAX_TURNS       16
#define NP_AG_MAX_MSGS        64
#define NP_AG_MAX_STEPS        8
#define NP_AG_MAX_WRITES      16
#define NP_AG_MAX_AUDIT       32
#define NP_AG_MAX_TEXT      8192    /* 单条消息文本上限 */
#define NP_AG_MAX_PATH       260
#define NP_AG_MAX_ID          64
#define NP_AG_MAX_MODEL       96
#define NP_AG_MAX_TAG         48
#define NP_AG_MAX_REASON     160
#define NP_AG_MAX_CTX       16384
#define NP_AG_MAX_RENDER    16384
#define NP_AG_MAX_LIST_CAP  2048    /* 写白名单字符串容量（逗号分隔） */
#define NP_AG_MAX_NOTE       256

/* 步骤状态值：与 np_plancard.h 的 NP_PLAN_* / cui_task_status 对齐。 */
#define NP_AG_STEP_PENDING   0
#define NP_AG_STEP_RUNNING   1
#define NP_AG_STEP_DONE      2
#define NP_AG_STEP_FAILED    3
#define NP_AG_STEP_SKIPPED   4

typedef enum {
    NP_AG_OK = 0,
    NP_AG_ERR_ARG,
    NP_AG_ERR_FULL,
    NP_AG_ERR_DENIED,      /* 写请求被门禁拒绝（fail-closed） */
    NP_AG_ERR_CANCELLED,   /* 会话已取消，拒绝后续输入 */
    NP_AG_ERR_STALE,       /* base_revision 过期（回读变更冲突） */
    NP_AG_ERR_IO           /* 会话快照读取失败 */
} np_ag_status_t;
const char *np_ag_status_name(np_ag_status_t s);

/* 消息角色 */
typedef enum {
    NP_AG_ROLE_USER = 0,
    NP_AG_ROLE_ASSISTANT,
    NP_AG_ROLE_TOOL,
    NP_AG_ROLE_SYSTEM
} np_ag_role_t;
const char *np_ag_role_name(np_ag_role_t r);

/* 写请求判定 */
typedef enum {
    NP_AG_WRITE_PENDING = 0,   /* 待审查（门禁通过，仍未落盘） */
    NP_AG_WRITE_ALLOWED,       /* 门禁通过（等价 np_sb ALLOW） */
    NP_AG_WRITE_DENIED_PATH,   /* 路径不在白名单 / 穿越 / 绝对路径 */
    NP_AG_WRITE_DENIED_TYPE,   /* 敏感类型（密钥/证书，explain-only） */
    NP_AG_WRITE_DENIED_STALE   /* base_revision 不匹配 */
} np_ag_write_state_t;
const char *np_ag_write_state_name(np_ag_write_state_t w);

/* 工具步骤（状态值 = NP_AG_STEP_*，可直接 cast 为 CUI 任务状态）。 */
typedef struct {
    char  title[NP_AG_MAX_TAG];
    char  detail[NP_AG_MAX_REASON];
    int   status;
} np_ag_step_t;

/* 会话消息 */
typedef struct {
    int           turn;             /* 所属轮次（1-based） */
    np_ag_role_t  role;
    char          text[NP_AG_MAX_TEXT];
    bool          truncated;
    bool          streaming;        /* 当前仍在接收流式块 */
    char          tool_id[NP_AG_MAX_TAG]; /* TOOL 消息的工具 id（可空） */
    bool          candidate;        /* 恒 true：AI 输出待确认 */
} np_ag_msg_t;

/* 待审查写请求（门禁通过后仍 candidate，落盘走补丁审查） */
typedef struct {
    char                 path[NP_AG_MAX_PATH];
    uint64_t             base_revision;  /* 生成时的基线版本 */
    uint64_t             seen_revision;  /* 回读时观察到的版本 */
    np_ag_write_state_t  state;
    bool                 candidate;      /* 恒 true */
    char                 reason[NP_AG_MAX_REASON];
} np_ag_write_t;

/* 审计事件（环形缓冲，有界） */
typedef struct {
    char  action[32];      /* write-request / observe / cancel / load / save */
    char  path[NP_AG_MAX_PATH];
    char  detail[NP_AG_MAX_REASON];
} np_ag_audit_t;

/* 会话（内存态；可选快照持久化） */
typedef struct {
    char             id[NP_AG_MAX_ID];
    char             backend[NP_AG_MAX_TAG];  /* cli / openai / maclaw / manual */
    char             model[NP_AG_MAX_MODEL];
    char             dir[NP_AG_MAX_PATH];     /* 会话目录（调用方给定） */
    char             write_allow[NP_AG_MAX_LIST_CAP]; /* 逗号分隔写白名单 */
    int              nturns;
    int              nmsgs;
    np_ag_msg_t      msgs[NP_AG_MAX_MSGS];
    int              nsteps;
    np_ag_step_t     steps[NP_AG_MAX_STEPS];
    int              nwrites;
    np_ag_write_t    writes[NP_AG_MAX_WRITES];
    int              naudit;
    np_ag_audit_t    audit[NP_AG_MAX_AUDIT];
    int              audit_head;             /* 环形写指针 */
    bool             cancelled;
    bool             truncated;
    char             note[NP_AG_MAX_NOTE];
} np_ag_session_t;

void np_ag_session_init(np_ag_session_t *s, const char *id, const char *backend,
                        const char *model, const char *dir);

/* 写白名单：逗号分隔的相对目录前缀；空 = 全部拒绝（fail-closed）。 */
void np_ag_set_write_allow(np_ag_session_t *s, const char *list);

/* 开始新轮次，返回轮次号（1-based）；MAX_TURNS 已满返回 -1。 */
int  np_ag_begin_turn(np_ag_session_t *s);

/* 追加一条消息（文本会被清洗，保留 UTF-8，控制字符折叠）。 */
np_ag_status_t np_ag_add(np_ag_session_t *s, np_ag_role_t role,
                         const char *text, const char *tool_id);

/* 流式块追加到当前 assistant 消息（滚动合并）；无当前流式消息时自动新建。
 * 会话已取消 → ERR_CANCELLED；文本超上限 → 截断并置 truncated。 */
np_ag_status_t np_ag_push_delta(np_ag_session_t *s, const char *delta);

/* 结束当前流式消息（streaming=false）。 */
np_ag_status_t np_ag_end_stream(np_ag_session_t *s);

/* 工具步骤（状态值 NP_AG_STEP_*，钳制 0..4）。 */
np_ag_status_t np_ag_add_step(np_ag_session_t *s, const char *title,
                              const char *detail, int status);
np_ag_status_t np_ag_set_step_status(np_ag_session_t *s, int index, int status);

/* 写请求门禁：路径必须相对、无盘符/穿越、命中白名单前缀，且非敏感类型。
 * 通过则记 PENDING 写请求（candidate=true）；拒绝则记 DENIED 审计并返回状态。 */
np_ag_status_t np_ag_request_write(np_ag_session_t *s, const char *path,
                                   uint64_t base_revision,
                                   np_ag_write_t *out);

/* 回读文件变更：对比 seen_revision 与既有 base_revision，不一致标 STALE；
 * 追加一条 TOOL 消息记录变更（file-change），并更新写请求的 seen_revision。 */
np_ag_status_t np_ag_observe_change(np_ag_session_t *s, int write_index,
                                    uint64_t seen_revision, const char *summary);

/* 取消会话（幂等）：置 cancelled，当前流式消息结束，后续 add/delta 拒绝。 */
void np_ag_cancel(np_ag_session_t *s);

/* 构造给 AI 的多轮上下文（含角色、轮次、工具步骤、写门禁提示）。 */
int np_ag_build_context(const np_ag_session_t *s, char *out, size_t cap);

/* 渲染 Markdown 报告（provenance + 消息 + 步骤 + 写请求 + 审计 + 边界）。 */
int np_ag_render(const np_ag_session_t *s, char *out, size_t cap);

/* 会话快照持久化：保存到 <dir>/<id>.session、从该文件加载。
 * 格式是简单键值行；文件缺失/格式错 → ERR_IO（fail-closed，不改 s）。 */
np_ag_status_t np_ag_save(const np_ag_session_t *s, const char *dir);
np_ag_status_t np_ag_load(np_ag_session_t *s, const char *dir, const char *id);

/* 审计查询（环形缓冲视图）：最近一条在 head-1，最旧在 head。 */
int np_ag_audit_count(const np_ag_session_t *s);
const np_ag_audit_t *np_ag_audit_at(const np_ag_session_t *s, int i);

#ifdef __cplusplus
}
#endif
#endif /* NP_AGENT_H */
