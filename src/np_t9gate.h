/* np_t9gate.h — T9: 自动更新与黄金样本回归联动（蓝图 S2/P2）。
 *
 * 蓝图原文：后台检查白名单版本；更新前跑 R8/DC9/F9 黄金样本；通过才切换，
 * 失败回滚并告警。
 *
 * 本模块只做「门禁 + 审计日志」这一层，与 np_updater（检查/下载/安装状态机）
 * 正交：
 *   - np_t9_gate_run：更新切换（安装）前，对当前构建的库 + tests/golden
 *     样例做 11 项进程内回归检查（R8 反汇编解析契约 / ELF 识别 / F9 OOXML
 *     与 SQLite 结构 / 格式识别 / DC9 等价验证自洽）。不联网、不 spawn、
 *     不调用任何 shell——与 test_r8_golden.c / test_dc9_golden.c /
 *     test_f9_golden.c 的核心校验点同源，但复用主程序已链接的库。
 *   - 门禁语义 fail-closed：只有 PASSED 允许切换；样例目录缺失 → BLOCKED
 *     （环境未就绪，区别于检查失败的 FAILED）；BLOCKED/FAILED 时 UI 可
 *     「人工放行」，放行必须记入 journal（审计不沉默）。
 *   - journal：最近 8 条更新事件（版本/时刻/门禁结果/已安装/已回滚/人工
 *     放行），newest-first，单行序列化存 config.ini；提供回滚标记与告警
 *     文本汇总。时钟由调用方注入（本模块不取系统时间）。
 *
 * UI-free 纯 C99；线程约定：单线程（内部静态解析缓冲）。
 */
#ifndef NP_T9GATE_H
#define NP_T9GATE_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------- 门禁状态机 ---------------- */
enum {
    NP_T9_IDLE = 0,     /* 未运行 */
    NP_T9_RUNNING = 1,  /* 检查进行中（本实现同步执行，调用方一般见不到） */
    NP_T9_PASSED = 2,   /* 全部通过 → 允许切换 */
    NP_T9_FAILED = 3,   /* 有检查未通过 → 阻止切换（严格模式） */
    NP_T9_BLOCKED = 4   /* 样例目录缺失/不可读 → fail-closed 阻止切换 */
};

/* ---------------- 单项检查结果 ---------------- */
typedef struct {
    char suite[12];    /* "R8" / "F9" / "DC9" */
    char name[80];     /* 检查名（面向用户的短描述） */
    bool ok;
    char detail[120];  /* 失败原因（成功时为空或简述） */
} np_t9_check_t;

#define NP_T9_MAX_CHECKS 16

typedef struct {
    int  state;                          /* 上述枚举 */
    int  nchecks, npassed;
    np_t9_check_t checks[NP_T9_MAX_CHECKS];
    char app_version[32];                /* 被测构建版本（调用方传入） */
    char fixtures_dir[300];              /* 本次使用的样例目录 */
    char error[128];                     /* BLOCKED 时的环境级原因 */
} np_t9_gate_t;

/* 初始化门禁（state=IDLE，清零所有检查）。app_version 可为 NULL/""。 */
void np_t9_gate_init(np_t9_gate_t *g, const char *app_version);

/* 运行黄金样本门禁（同步、进程内）。fixtures_dir 为 tests/golden 样例目录；
 * 目录不存在或关键样例全部缺失 → BLOCKED。返回 state（== NP_T9_PASSED 才
 * 允许切换）。g 必须先 init。 */
int np_t9_gate_run(np_t9_gate_t *g, const char *fixtures_dir);

/* 门禁是否放行切换。只认 PASSED。 */
bool np_t9_gate_allows(const np_t9_gate_t *g);

/* ---------------- 更新日志（审计 + 回滚标记） ---------------- */
#define NP_T9_JOURNAL_MAX 8

typedef struct {
    char version[32];
    long ts;             /* epoch 秒；调用方注入 */
    int  result;         /* NP_T9_PASSED / FAILED / BLOCKED */
    bool installed;      /* 本次更新已批准安装（切换发生） */
    bool rolled_back;    /* 已标记回滚 */
    bool overridden;     /* 门禁未过但人工放行 */
} np_t9_journal_entry_t;

typedef struct {
    int n;               /* 有效条数（0..NP_T9_JOURNAL_MAX） */
    np_t9_journal_entry_t e[NP_T9_JOURNAL_MAX];  /* newest-first */
} np_t9_journal_t;

void np_t9_journal_init(np_t9_journal_t *j);

/* 记录一条事件；newest-first，超出 NP_T9_JOURNAL_MAX 丢弃最旧。
 * ts 由调用方注入。version 为空串时按参数错误忽略（返回 false）。 */
bool np_t9_journal_record(np_t9_journal_t *j, const char *version,
                          int result, long ts);

/* 标记最近一条 version 匹配且未回滚的条目为已回滚。 */
bool np_t9_journal_rollback(np_t9_journal_t *j, const char *version);

/* 标记最近一条 version 匹配且未安装的条目为已安装。 */
bool np_t9_journal_mark_installed(np_t9_journal_t *j, const char *version);

/* 汇总告警文本：存在「人工放行」或「已回滚」条目时返回一段面向用户的
 * 摘要（写入 out，newest-first 最多 3 条），否则返回空串。out 可为 NULL
 * （此时只返回是否需要告警）。 */
bool np_t9_alert_text(const np_t9_journal_t *j, char *out, size_t cap);

/* ---------------- 持久化（单行，存 config.ini t9_journal 键） ----------------
 * 格式：v|ts|result|i|rb|ov;v|ts|...（';' 分隔条目，newest-first）。
 * 字段含 '|' 或 ';' 或超长 → 拒绝（fail-closed，不截断不猜测）。 */
bool np_t9_journal_save(const np_t9_journal_t *j, char *out, size_t cap);
/* 解析整串；任何一段非法 → 整体拒绝（*j 不动）。out 可为 NULL 表示只验。 */
bool np_t9_journal_load(np_t9_journal_t *j, const char *s);

#ifdef __cplusplus
}
#endif
#endif /* NP_T9GATE_H */
