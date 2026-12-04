/* test_agent.c — C2 本地 Agent 会话化单元测试（C99 / 无 UI）. */
#include "np_agent.h"
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#define MKDIR(d) _mkdir(d)
#else
#include <sys/stat.h>
#define MKDIR(d) mkdir(d, 0777)
#endif

static int checks = 0, failures = 0;
#define CHECK(c) do { checks++; if (!(c)) { \
    printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

/* 大结果结构体放静态区，避免 MSVC 1MB 默认栈溢出。 */
static np_ag_session_t g_s;
static np_ag_session_t g_loaded;   /* 会话结构 >1MB：必须静态，避免栈溢出 */
static np_ag_write_t g_w;
static char g_buf[NP_AG_MAX_RENDER];
static char g_ctx[NP_AG_MAX_CTX];

/* ---------- 状态 / 名称 ---------- */
static void test_names(void)
{
    CHECK(strcmp(np_ag_status_name(NP_AG_OK), "OK") == 0);
    CHECK(strcmp(np_ag_status_name(NP_AG_ERR_ARG), "ERR_ARG") == 0);
    CHECK(strcmp(np_ag_status_name(NP_AG_ERR_FULL), "ERR_FULL") == 0);
    CHECK(strcmp(np_ag_status_name(NP_AG_ERR_DENIED), "ERR_DENIED") == 0);
    CHECK(strcmp(np_ag_status_name(NP_AG_ERR_CANCELLED), "ERR_CANCELLED") == 0);
    CHECK(strcmp(np_ag_status_name(NP_AG_ERR_STALE), "ERR_STALE") == 0);
    CHECK(strcmp(np_ag_status_name(NP_AG_ERR_IO), "ERR_IO") == 0);
    CHECK(strcmp(np_ag_role_name(NP_AG_ROLE_USER), "user") == 0);
    CHECK(strcmp(np_ag_role_name(NP_AG_ROLE_ASSISTANT), "assistant") == 0);
    CHECK(strcmp(np_ag_role_name(NP_AG_ROLE_TOOL), "tool") == 0);
    CHECK(strcmp(np_ag_role_name(NP_AG_ROLE_SYSTEM), "system") == 0);
    CHECK(strcmp(np_ag_write_state_name(NP_AG_WRITE_PENDING), "pending") == 0);
    CHECK(strcmp(np_ag_write_state_name(NP_AG_WRITE_ALLOWED), "allowed") == 0);
    CHECK(strcmp(np_ag_write_state_name(NP_AG_WRITE_DENIED_PATH), "denied-path") == 0);
    CHECK(strcmp(np_ag_write_state_name(NP_AG_WRITE_DENIED_TYPE), "denied-type") == 0);
    CHECK(strcmp(np_ag_write_state_name(NP_AG_WRITE_DENIED_STALE), "denied-stale") == 0);
}

/* ---------- 会话初始化 / 轮次 / 消息 ---------- */
static void test_messages(void)
{
    np_ag_session_init(&g_s, "s1", "cli", "claude-3", "sessions");
    CHECK(strcmp(g_s.id, "s1") == 0);
    CHECK(strcmp(g_s.backend, "cli") == 0);
    CHECK(strstr(g_s.note, "只读") != NULL);
    CHECK(np_ag_begin_turn(&g_s) == 1);
    CHECK(np_ag_begin_turn(&g_s) == 2);
    CHECK(np_ag_add(&g_s, NP_AG_ROLE_USER, "修复这个 bug", NULL) == NP_AG_OK);
    CHECK(g_s.nmsgs == 1);
    CHECK(g_s.msgs[0].turn == 2); /* 归属最新轮次 */
    CHECK(g_s.msgs[0].candidate == false); /* 用户消息非候选 */
    CHECK(np_ag_add(&g_s, NP_AG_ROLE_ASSISTANT, "好的，我来分析", NULL) == NP_AG_OK);
    CHECK(g_s.msgs[1].candidate == true);
    CHECK(np_ag_add(&g_s, NP_AG_ROLE_TOOL, "读取 file.c", "fs-read") == NP_AG_OK);
    CHECK(strcmp(g_s.msgs[2].tool_id, "fs-read") == 0);
    /* 空文本 / NULL 参数 */
    CHECK(np_ag_add(&g_s, NP_AG_ROLE_USER, "", NULL) == NP_AG_ERR_ARG);
    CHECK(np_ag_add(&g_s, NP_AG_ROLE_USER, NULL, NULL) == NP_AG_ERR_ARG);
    CHECK(np_ag_add(NULL, NP_AG_ROLE_USER, "x", NULL) == NP_AG_ERR_ARG);
}

/* ---------- 流式块 ---------- */
static void test_stream(void)
{
    np_ag_session_init(&g_s, "s2", "cli", "", "sessions");
    np_ag_begin_turn(&g_s);
    /* 无当前流式消息 → 自动新建 */
    CHECK(np_ag_push_delta(&g_s, "hel") == NP_AG_OK);
    CHECK(g_s.nmsgs == 1);
    CHECK(g_s.msgs[0].role == NP_AG_ROLE_ASSISTANT);
    CHECK(g_s.msgs[0].streaming == true);
    CHECK(np_ag_push_delta(&g_s, "lo ") == NP_AG_OK);
    CHECK(np_ag_push_delta(&g_s, "world") == NP_AG_OK);
    CHECK(strcmp(g_s.msgs[0].text, "hello world") == 0);
    CHECK(np_ag_end_stream(&g_s) == NP_AG_OK);
    CHECK(g_s.msgs[0].streaming == false);
    /* end_stream 幂等 */
    CHECK(np_ag_end_stream(&g_s) == NP_AG_OK);
    /* 控制字符折叠为空格 */
    CHECK(np_ag_push_delta(&g_s, "a\nb\tc") == NP_AG_OK);
    CHECK(strcmp(g_s.msgs[g_s.nmsgs - 1].text, "a b c") == 0);
}

/* ---------- 工具步骤 ---------- */
static void test_steps(void)
{
    np_ag_session_init(&g_s, "s3", "cli", "", "sessions");
    CHECK(np_ag_add_step(&g_s, "检查授权", "需首次授权", NP_AG_STEP_PENDING) == NP_AG_OK);
    CHECK(np_ag_add_step(&g_s, "安装工具", "将自动安装 X", NP_AG_STEP_RUNNING) == NP_AG_OK);
    CHECK(np_ag_add_step(&g_s, "越界钳制", "", 99) == NP_AG_OK);
    CHECK(g_s.steps[2].status == 4);
    CHECK(np_ag_add_step(&g_s, "负数钳制", "", -5) == NP_AG_OK);
    CHECK(g_s.steps[3].status == 0);
    CHECK(np_ag_set_step_status(&g_s, 0, NP_AG_STEP_DONE) == NP_AG_OK);
    CHECK(g_s.steps[0].status == NP_AG_STEP_DONE);
    CHECK(np_ag_set_step_status(&g_s, -1, 2) == NP_AG_ERR_ARG);
    CHECK(np_ag_set_step_status(&g_s, 99, 2) == NP_AG_ERR_ARG);
    CHECK(np_ag_add_step(&g_s, "", "", 0) == NP_AG_ERR_ARG);
}

/* ---------- 写门禁 ---------- */
static void test_write_gate(void)
{
    np_ag_session_init(&g_s, "s4", "cli", "", "sessions");
    np_ag_set_write_allow(&g_s, "src/,docs/");
    /* 命中白名单前缀 */
    CHECK(np_ag_request_write(&g_s, "src/main.c", 5, &g_w) == NP_AG_OK);
    CHECK(g_w.state == NP_AG_WRITE_ALLOWED);
    CHECK(g_w.candidate == true);
    CHECK(g_w.base_revision == 5);
    CHECK(g_s.nwrites == 1);
    /* 未命中前缀 */
    CHECK(np_ag_request_write(&g_s, "other/x.c", 1, &g_w) == NP_AG_ERR_DENIED);
    CHECK(g_w.state == NP_AG_WRITE_DENIED_PATH);
    CHECK(g_s.nwrites == 1); /* 拒绝不入写集 */
    /* 绝对路径 / 盘符 / 穿越 / 反斜杠 */
    CHECK(np_ag_request_write(&g_s, "/abs/x.c", 1, &g_w) == NP_AG_ERR_DENIED);
    CHECK(np_ag_request_write(&g_s, "C:\\proj\\x.c", 1, &g_w) == NP_AG_ERR_DENIED);
    CHECK(np_ag_request_write(&g_s, "src/../secret.c", 1, &g_w) == NP_AG_ERR_DENIED);
    CHECK(np_ag_request_write(&g_s, "src\\x.c", 1, &g_w) == NP_AG_ERR_DENIED);
    /* 敏感类型（在白名单目录内也应拒绝） */
    CHECK(np_ag_request_write(&g_s, "docs/server.key", 1, &g_w) == NP_AG_ERR_DENIED);
    CHECK(g_w.state == NP_AG_WRITE_DENIED_TYPE);
    /* 拒绝有审计 */
    CHECK(np_ag_audit_count(&g_s) >= 5);
}

static void test_write_gate_empty_allow(void)
{
    np_ag_session_init(&g_s, "s4b", "cli", "", "sessions");
    /* 空白名单：全部拒绝（fail-closed） */
    CHECK(np_ag_request_write(&g_s, "src/main.c", 1, &g_w) == NP_AG_ERR_DENIED);
    CHECK(g_w.state == NP_AG_WRITE_DENIED_PATH);
    CHECK(strstr(g_w.reason, "白名单") != NULL);
    np_ag_set_write_allow(&g_s, "src/");
    CHECK(np_ag_request_write(&g_s, "src/main.c", 1, &g_w) == NP_AG_OK);
}

/* ---------- 回读变更 ---------- */
static void test_observe(void)
{
    int before;
    np_ag_session_init(&g_s, "s5", "cli", "", "sessions");
    np_ag_set_write_allow(&g_s, "src/");
    CHECK(np_ag_request_write(&g_s, "src/a.c", 7, &g_w) == NP_AG_OK);
    before = g_s.nmsgs;
    /* 版本一致 → 记录 TOOL file-change 消息 */
    CHECK(np_ag_observe_change(&g_s, 0, 7, "内容已核对") == NP_AG_OK);
    CHECK(g_s.nmsgs == before + 1);
    CHECK(g_s.msgs[g_s.nmsgs - 1].role == NP_AG_ROLE_TOOL);
    CHECK(g_s.writes[0].state == NP_AG_WRITE_ALLOWED);
    /* 版本不一致 → STALE */
    CHECK(np_ag_observe_change(&g_s, 0, 8, "外部改动") == NP_AG_ERR_STALE);
    CHECK(g_s.writes[0].state == NP_AG_WRITE_DENIED_STALE);
    CHECK(np_ag_observe_change(&g_s, 0, 7, "") == NP_AG_ERR_ARG);
    CHECK(np_ag_observe_change(&g_s, 99, 7, "x") == NP_AG_ERR_ARG);
}

/* ---------- 取消 fail-closed ---------- */
static void test_cancel(void)
{
    np_ag_session_init(&g_s, "s6", "cli", "", "sessions");
    np_ag_begin_turn(&g_s);
    CHECK(np_ag_push_delta(&g_s, "partial") == NP_AG_OK);
    np_ag_cancel(&g_s);
    CHECK(g_s.cancelled == true);
    CHECK(g_s.msgs[0].streaming == false); /* 流式消息结束 */
    CHECK(np_ag_begin_turn(&g_s) == -1);
    CHECK(np_ag_add(&g_s, NP_AG_ROLE_ASSISTANT, "后续", NULL) == NP_AG_ERR_CANCELLED);
    CHECK(np_ag_push_delta(&g_s, "more") == NP_AG_ERR_CANCELLED);
    CHECK(np_ag_request_write(&g_s, "src/a.c", 1, &g_w) == NP_AG_ERR_CANCELLED);
    CHECK(np_ag_observe_change(&g_s, 0, 1, "x") == NP_AG_ERR_CANCELLED);
    /* 幂等 */
    np_ag_cancel(&g_s);
    CHECK(np_ag_audit_count(&g_s) == 1);
}

/* ---------- 上下文 / 渲染 ---------- */
static void test_context_render(void)
{
    int n;
    np_ag_session_init(&g_s, "s7", "cli", "gpt-x", "sessions");
    np_ag_set_write_allow(&g_s, "src/");
    np_ag_begin_turn(&g_s);
    CHECK(np_ag_add(&g_s, NP_AG_ROLE_USER, "请修复", NULL) == NP_AG_OK);
    CHECK(np_ag_add(&g_s, NP_AG_ROLE_ASSISTANT, "分析完成", NULL) == NP_AG_OK);
    CHECK(np_ag_add_step(&g_s, "检查", "授权检查", NP_AG_STEP_DONE) == NP_AG_OK);
    CHECK(np_ag_request_write(&g_s, "src/a.c", 3, &g_w) == NP_AG_OK);

    n = np_ag_build_context(&g_s, g_ctx, sizeof g_ctx);
    CHECK(n > 0);
    CHECK(strstr(g_ctx, "s7") != NULL);
    CHECK(strstr(g_ctx, "gpt-x") != NULL);
    CHECK(strstr(g_ctx, "[轮1]") != NULL);
    CHECK(strstr(g_ctx, "多轮消息") != NULL);
    CHECK(strstr(g_ctx, "工具步骤") != NULL);
    CHECK(strstr(g_ctx, "待审查写请求") != NULL);
    CHECK(strstr(g_ctx, "src/a.c") != NULL);
    CHECK(strstr(g_ctx, "白名单") != NULL);

    n = np_ag_render(&g_s, g_buf, sizeof g_buf);
    CHECK(n > 0);
    CHECK(strstr(g_buf, "# C2") != NULL);
    CHECK(strstr(g_buf, "会话元信息") != NULL);
    CHECK(strstr(g_buf, "多轮消息") != NULL);
    CHECK(strstr(g_buf, "工具步骤") != NULL);
    CHECK(strstr(g_buf, "待审查写请求") != NULL);
    CHECK(strstr(g_buf, "审计") != NULL);
    CHECK(strstr(g_buf, "诚实边界") != NULL);
}

/* ---------- 快照持久化往返 ---------- */
static void test_persistence(void)
{
    np_ag_session_t *loaded = &g_loaded;
    const char *dir = "build-msvc"; /* runIn=repo；自建，CI 干净树无此目录 */
    MKDIR(dir);                     /* 已存在也无害；save 不创建父目录 */
    np_ag_session_init(&g_s, "c2_roundtrip", "cli", "model-x", dir);
    np_ag_set_write_allow(&g_s, "src/");
    np_ag_begin_turn(&g_s);
    CHECK(np_ag_add(&g_s, NP_AG_ROLE_USER, "round trip test", NULL) == NP_AG_OK);
    CHECK(np_ag_add(&g_s, NP_AG_ROLE_ASSISTANT, "reply text", NULL) == NP_AG_OK);
    CHECK(np_ag_add_step(&g_s, "step one", "detail", NP_AG_STEP_DONE) == NP_AG_OK);
    CHECK(np_ag_request_write(&g_s, "src/x.c", 42, &g_w) == NP_AG_OK);
    CHECK(np_ag_save(&g_s, dir) == NP_AG_OK);

    memset(loaded, 0, sizeof *loaded);
    CHECK(np_ag_load(loaded, dir, "c2_roundtrip") == NP_AG_OK);
    CHECK(strcmp(loaded->id, "c2_roundtrip") == 0);
    CHECK(strcmp(loaded->backend, "cli") == 0);
    CHECK(strcmp(loaded->model, "model-x") == 0);
    CHECK(loaded->nturns == 1);
    CHECK(loaded->nmsgs == 2);
    CHECK(strcmp(loaded->msgs[0].text, "round trip test") == 0);
    CHECK(strcmp(loaded->msgs[1].text, "reply text") == 0);
    CHECK(loaded->nsteps == 1);
    CHECK(loaded->steps[0].status == NP_AG_STEP_DONE);
    CHECK(loaded->nwrites == 1);
    CHECK(strcmp(loaded->writes[0].path, "src/x.c") == 0);
    CHECK(loaded->writes[0].base_revision == 42);

    /* 不存在 → ERR_IO（fail-closed，不改 s） */
    CHECK(np_ag_load(loaded, dir, "c2_no_such_session") == NP_AG_ERR_IO);
}

/* ---------- fail-closed / 容量 ---------- */
static void test_fail_closed(void)
{
    np_ag_session_init(&g_s, "s8", "cli", "", "sessions");
    CHECK(np_ag_build_context(&g_s, NULL, 0) == -1);
    CHECK(np_ag_render(NULL, g_buf, sizeof g_buf) == -1);
    CHECK(np_ag_audit_at(&g_s, -1) == NULL);
    CHECK(np_ag_audit_at(&g_s, 0) == NULL);
    CHECK(np_ag_push_delta(&g_s, NULL) == NP_AG_ERR_ARG);
    CHECK(np_ag_end_stream(NULL) == NP_AG_ERR_ARG);
    np_ag_set_write_allow(NULL, "src/"); /* void：NULL 安全，无断言 */
    CHECK(np_ag_save(NULL, "sessions") == NP_AG_ERR_ARG);
    CHECK(np_ag_load(NULL, "sessions", "x") == NP_AG_ERR_ARG);
    /* 轮次上限 */
    {
        int i;
        int last = 0;
        for (i = 0; i < NP_AG_MAX_TURNS + 3; ++i) {
            int t = np_ag_begin_turn(&g_s);
            if (t > 0) last = t;
        }
        CHECK(last == NP_AG_MAX_TURNS);
        CHECK(g_s.truncated == true);
    }
}

int main(void)
{
    test_names();
    test_messages();
    test_stream();
    test_steps();
    test_write_gate();
    test_write_gate_empty_allow();
    test_observe();
    test_cancel();
    test_context_render();
    test_persistence();
    test_fail_closed();
    printf("test_agent: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
