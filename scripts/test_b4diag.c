/* test_b4diag.c — B4 诊断→修复闭环单元测试（C99 / 无 UI）. */
#include "np_b4diag.h"
#include <stdio.h>
#include <string.h>

static int checks = 0, failures = 0;
#define CHECK(c) do { checks++; if (!(c)) { \
    printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

/* 大结果结构体放静态区，避免 MSVC 1MB 默认栈溢出（DC6 踩过坑）。 */
static np_b4_result_t g_r;
static np_b4_fixset_t g_f;
static char g_ctx[NP_B4_MAX_CTX];
static char g_report[NP_B4_MAX_RENDER];

/* ---------- 状态/名称 ---------- */
static void test_names(void)
{
    CHECK(strcmp(np_b4_status_name(NP_B4_OK), "OK") == 0);
    CHECK(strcmp(np_b4_status_name(NP_B4_ERR_ARG), "ERR_ARG") == 0);
    CHECK(strcmp(np_b4_status_name(NP_B4_ERR_FULL), "ERR_FULL") == 0);
    CHECK(strcmp(np_b4_status_name(NP_B4_ERR_PARSE), "ERR_PARSE") == 0);
    CHECK(strcmp(np_b4_status_name(NP_B4_ERR_NOFIX), "ERR_NOFIX") == 0);
    CHECK(strcmp(np_b4_severity_name(NP_B4_SEV_ERROR), "error") == 0);
    CHECK(strcmp(np_b4_severity_name(NP_B4_SEV_WARNING), "warning") == 0);
    CHECK(strcmp(np_b4_severity_name(NP_B4_SEV_HINT), "hint") == 0);
    CHECK(strcmp(np_b4_source_kind_name(NP_B4_SRC_COMPILE), "compile") == 0);
    CHECK(strcmp(np_b4_source_kind_name(NP_B4_SRC_SEARCH), "search") == 0);
    CHECK(strcmp(np_b4_source_kind_name(NP_B4_SRC_UNKNOWN), "unknown") == 0);
}

/* ---------- 初始化 / 手动添加 / 去重 ---------- */
static void test_add_dedup(void)
{
    np_b4_result_init(&g_r);
    CHECK(g_r.n == 0);
    CHECK(strstr(g_r.note, "只读") != NULL);
    CHECK(np_b4_add(&g_r, NP_B4_SEV_ERROR, NP_B4_SRC_COMPILE,
                    "main.c", 12, 5, "C1234", "undeclared identifier", "msvc") == NP_B4_OK);
    CHECK(g_r.n == 1);
    CHECK(g_r.items[0].candidate == true);
    CHECK(g_r.items[0].has_location == true);
    CHECK(g_r.items[0].index == 0);
    /* 完全相同 → 去重 */
    CHECK(np_b4_add(&g_r, NP_B4_SEV_ERROR, NP_B4_SRC_COMPILE,
                    "main.c", 12, 5, "C1234", "undeclared identifier", "msvc") == NP_B4_OK);
    CHECK(g_r.n == 1);
    CHECK(g_r.n_duplicates == 1);
    /* 不同行 → 保留 */
    CHECK(np_b4_add(&g_r, NP_B4_SEV_WARNING, NP_B4_SRC_LINT,
                    "main.c", 20, 0, "", "unused var", "clang-tidy") == NP_B4_OK);
    CHECK(g_r.n == 2);
    /* 无位置 */
    CHECK(np_b4_add(&g_r, NP_B4_SEV_ERROR, NP_B4_SRC_SYNTAX,
                    NULL, 0, 0, NULL, "generic failure", "gcc") == NP_B4_OK);
    CHECK(g_r.n == 3);
    CHECK(g_r.n_no_location == 1);
    CHECK(g_r.items[2].has_location == false);
    CHECK(g_r.items[2].file[0] == '\0');
    /* 空消息 → 拒绝 */
    CHECK(np_b4_add(&g_r, NP_B4_SEV_ERROR, NP_B4_SRC_COMPILE,
                    "x.c", 1, 1, "", "", "gcc") == NP_B4_ERR_ARG);
    CHECK(g_r.n == 3);
}

/* ---------- 多格式解析 ---------- */
static void test_parse_formats(void)
{
    const char *log =
        "main.c:12:5: error: 'x' undeclared [-Werror]\n"
        "foo.c:7: warning: unused variable 'y'\n"
        "C:\\proj\\src\\app.cpp(23,9): error C2065: 'z': undeclared identifier\n"
        "notes.md:42: TODO: fix this later\n"
        "ERROR: build failed with code 1\n"
        "gibberish line without location or severity\n";
    int added = -1;
    np_b4_result_init(&g_r);
    CHECK(np_b4_parse_log(&g_r, log, "mixed", &added) == NP_B4_OK);
    CHECK(added == 5); /* 最后一行无严重度无位置 → 忽略 */
    CHECK(g_r.n == 5);
    /* GCC: file:line:col: error: msg [-Wflag] */
    {
        const np_b4_problem_t *p = np_b4_get(&g_r, 0);
        CHECK(p != NULL);
        CHECK(p->severity == NP_B4_SEV_ERROR);
        CHECK(p->line == 12 && p->column == 5);
        CHECK(strcmp(p->file, "main.c") == 0);
        CHECK(strcmp(p->code, "-Werror") == 0);
        CHECK(strstr(p->message, "undeclared") != NULL);
        CHECK(strstr(p->message, "[-Werror]") == NULL); /* 尾部 code 已剥 */
        CHECK(p->source_kind == NP_B4_SRC_COMPILE);
    }
    /* GCC 简化: file:line: warning: msg */
    {
        const np_b4_problem_t *p = np_b4_get(&g_r, 1);
        CHECK(p != NULL);
        CHECK(p->severity == NP_B4_SEV_WARNING);
        CHECK(p->line == 7 && p->column == 0);
        CHECK(strcmp(p->file, "foo.c") == 0);
        CHECK(strstr(p->message, "unused variable") != NULL);
    }
    /* MSVC + Windows 盘符: C:\...\app.cpp(23,9): error C2065: msg */
    {
        const np_b4_problem_t *p = np_b4_get(&g_r, 2);
        CHECK(p != NULL);
        CHECK(p->severity == NP_B4_SEV_ERROR);
        CHECK(p->line == 23 && p->column == 9);
        CHECK(strcmp(p->file, "C:\\proj\\src\\app.cpp") == 0);
        CHECK(strcmp(p->code, "C2065") == 0);
        CHECK(strstr(p->message, "undeclared identifier") != NULL);
    }
    /* 搜索结果: file:line: msg（冒号后含正文） */
    {
        const np_b4_problem_t *p = np_b4_get(&g_r, 3);
        CHECK(p != NULL);
        CHECK(p->source_kind == NP_B4_SRC_SEARCH);
        CHECK(p->severity == NP_B4_SEV_INFO);
        CHECK(p->line == 42 && p->column == 0);
        CHECK(strcmp(p->file, "notes.md") == 0);
        CHECK(strstr(p->message, "TODO: fix this later") != NULL); /* 消息内冒号保留 */
    }
    /* 无位置: ERROR: msg */
    {
        const np_b4_problem_t *p = np_b4_get(&g_r, 4);
        CHECK(p != NULL);
        CHECK(p->has_location == false);
        CHECK(p->severity == NP_B4_SEV_ERROR);
        CHECK(strstr(p->message, "build failed") != NULL);
    }
    CHECK(g_r.n_no_location == 1);
}

/* ---------- 中文严重度 / 非法行号 fail-closed ---------- */
static void test_parse_edge(void)
{
    const char *log =
        "x.c:0:99: error: bad line number\n"     /* line=0 → 无位置但诊断保留 */
        "y.c:abc:5: error: bad digits\n"         /* 非数字 → 无位置 */
        "z.c:5: 错误: \xe8\xaf\xa5\xe8\xaf\xaf\xe7\xa0\x81\n"; /* 中文"错误" */
    int added = -1;
    np_b4_result_init(&g_r);
    CHECK(np_b4_parse_log(&g_r, log, "edge", &added) == NP_B4_OK);
    CHECK(added == 3);
    CHECK(g_r.items[0].has_location == false);
    CHECK(g_r.items[1].has_location == false);
    /* "z.c:5: 错误: ..." → 中文"错误"被识别为 ERROR，位置解析出 z.c:5 */
    CHECK(g_r.items[2].severity == NP_B4_SEV_ERROR);
    CHECK(g_r.items[2].line == 5);
    CHECK(g_r.items[2].message[0] != '\0'); /* 中文消息保留（UTF-8 高位字节） */
}

/* ---------- 排序 ---------- */
static void test_sort(void)
{
    np_b4_result_init(&g_r);
    CHECK(np_b4_add(&g_r, NP_B4_SEV_INFO, NP_B4_SRC_COMPILE, "b.c", 1, 0, "", "info", "x") == NP_B4_OK);
    CHECK(np_b4_add(&g_r, NP_B4_SEV_ERROR, NP_B4_SRC_COMPILE, "b.c", 1, 0, "", "err-b", "x") == NP_B4_OK);
    CHECK(np_b4_add(&g_r, NP_B4_SEV_ERROR, NP_B4_SRC_COMPILE, "a.c", 30, 0, "", "err-a", "x") == NP_B4_OK);
    CHECK(np_b4_add(&g_r, NP_B4_SEV_ERROR, NP_B4_SRC_COMPILE, "a.c", 10, 0, "", "err-a2", "x") == NP_B4_OK);
    np_b4_sort(&g_r);
    /* error 优先；同 error 按文件 a→b；同文件按行 10→30；info 最后 */
    CHECK(g_r.items[0].severity == NP_B4_SEV_ERROR && strcmp(g_r.items[0].file, "a.c") == 0 && g_r.items[0].line == 10);
    CHECK(g_r.items[1].severity == NP_B4_SEV_ERROR && strcmp(g_r.items[1].file, "a.c") == 0 && g_r.items[1].line == 30);
    CHECK(g_r.items[2].severity == NP_B4_SEV_ERROR && strcmp(g_r.items[2].file, "b.c") == 0);
    CHECK(g_r.items[3].severity == NP_B4_SEV_INFO);
    /* index 字段保留原序 */
    CHECK(g_r.items[0].index == 3);
}

/* ---------- 上下文 / AI 回填 ---------- */
static void test_context_and_ai(void)
{
    const char *ai =
        "0|const int x = 42;|x 未声明，补定义|90\n"
        "1|int y = 0;|去掉 unused|75\n"
        "99|ghost fix|越界编号应被拒|50\n"
        "garbage line\n"
        "2|修复文本|\xe4\xb8\xad\xe6\x96\x87\xe7\x90\x86\xe7\x94\xb1|88\n"; /* 中文理由 */
    int n;
    np_b4_result_init(&g_r);
    np_b4_fixset_init(&g_f);
    CHECK(np_b4_add(&g_r, NP_B4_SEV_ERROR, NP_B4_SRC_COMPILE, "m.c", 1, 1, "C1", "undeclared", "msvc") == NP_B4_OK);
    CHECK(np_b4_add(&g_r, NP_B4_SEV_WARNING, NP_B4_SRC_LINT, "m.c", 2, 0, "", "unused", "lint") == NP_B4_OK);
    CHECK(np_b4_add(&g_r, NP_B4_SEV_HINT, NP_B4_SRC_SEARCH, "m.c", 3, 0, "", "todo", "find") == NP_B4_OK);

    n = np_b4_build_context(&g_r, &g_f, g_ctx, sizeof g_ctx);
    CHECK(n > 0);
    CHECK(strstr(g_ctx, "编号|修复后文本|理由|置信度") != NULL);
    CHECK(strstr(g_ctx, "[0]") != NULL && strstr(g_ctx, "[2]") != NULL);
    CHECK(strstr(g_ctx, "m.c:1:1") != NULL);

    CHECK(np_b4_apply_ai(&g_f, &g_r, ai) == NP_B4_OK);
    CHECK(g_f.n == 3);                 /* 有效 3 条 */
    CHECK(g_f.n_rejected == 2);        /* 越界编号 + 无分隔符 */
    CHECK(g_f.ai_used == true);
    CHECK(g_f.items[0].problem_index == 0);
    CHECK(g_f.items[0].conf == 90);
    CHECK(strcmp(g_f.items[0].fixed_text, "const int x = 42;") == 0);
    CHECK(g_f.items[1].conf == 75);
    CHECK(strstr(g_f.items[2].reason, "中文理由") != NULL); /* UTF-8 未被剥 */
    CHECK(g_f.items[2].candidate == true);
}

/* ---------- fail-closed ---------- */
static void test_fail_closed(void)
{
    np_b4_result_init(&g_r);
    np_b4_fixset_init(&g_f);
    CHECK(np_b4_parse_log(&g_r, "", "empty", NULL) == NP_B4_ERR_PARSE);
    CHECK(np_b4_parse_log(&g_r, "no loc no sev\njust text\n", "x", NULL) == NP_B4_ERR_PARSE);
    CHECK(np_b4_parse_log(&g_r, NULL, "x", NULL) == NP_B4_ERR_ARG);
    CHECK(np_b4_parse_log(NULL, "x.c:1: error: x", "x", NULL) == NP_B4_ERR_ARG);
    CHECK(np_b4_get(&g_r, -1) == NULL);
    CHECK(np_b4_get(&g_r, 0) == NULL);
    /* AI 回填无有效条目 */
    CHECK(np_b4_apply_ai(&g_f, &g_r, "garbage\nnope\n") == NP_B4_ERR_NOFIX);
    CHECK(g_f.n == 0);
    CHECK(np_b4_apply_ai(&g_f, &g_r, NULL) == NP_B4_ERR_ARG);
    /* 容量满：一次性塞入 > NP_B4_MAX_PROBLEMS 条不同诊断 */
    {
        int i;
        char line[64];
        np_b4_result_init(&g_r);
        for (i = 1; i <= NP_B4_MAX_PROBLEMS + 5; ++i) {
            snprintf(line, sizeof line, "f.c:%d:5: error: msg %d", i, i);
            (void)np_b4_parse_log(&g_r, line, "bulk", NULL);
        }
        CHECK(g_r.n == NP_B4_MAX_PROBLEMS);
        CHECK(g_r.truncated == true);
    }
}

/* ---------- 渲染 ---------- */
static void test_render(void)
{
    int n;
    np_b4_result_init(&g_r);
    np_b4_fixset_init(&g_f);
    CHECK(np_b4_add(&g_r, NP_B4_SEV_ERROR, NP_B4_SRC_COMPILE, "a.c", 9, 3, "C1", "bad thing", "msvc") == NP_B4_OK);
    CHECK(np_b4_apply_ai(&g_f, &g_r, "0|fixed text|why|80\n") == NP_B4_OK);
    n = np_b4_render(&g_r, &g_f, g_report, sizeof g_report);
    CHECK(n > 0);
    CHECK(strstr(g_report, "# B4") != NULL);
    CHECK(strstr(g_report, "来源标记") != NULL);
    CHECK(strstr(g_report, "诊断清单") != NULL);
    CHECK(strstr(g_report, "修复候选") != NULL);
    CHECK(strstr(g_report, "诚实边界") != NULL);
    CHECK(strstr(g_report, "a.c:9:3") != NULL);
    CHECK(strstr(g_report, "fixed text") != NULL);
    CHECK(strstr(g_report, "拒绝条目：0") != NULL);
}

/* ---------- 一键收集（注入回调） ---------- */
static bool fix_cb(const char *ctx, char *out, size_t cap, void *user)
{
    (void)user;
    if (!strstr(ctx, "[0]")) return false;
    snprintf(out, cap, "0|auto fix|cb reason|70\n");
    return true;
}
static bool fix_cb_bad(const char *ctx, char *out, size_t cap, void *user)
{
    (void)ctx; (void)out; (void)cap; (void)user;
    return false; /* fail-closed：不产生候选 */
}
static void test_collect(void)
{
    const char *log = "a.c:1:1: error: oops [-Wx]\n";
    np_b4_result_init(&g_r);
    np_b4_fixset_init(&g_f);
    CHECK(np_b4_collect(&g_r, &g_f, log, "gcc", fix_cb, NULL) == NP_B4_OK);
    CHECK(g_r.n == 1);
    CHECK(g_r.ai_used == true);
    CHECK(g_f.n == 1);
    CHECK(strcmp(g_f.items[0].fixed_text, "auto fix") == 0);

    /* AI 回调不可用 → fail-closed，诊断仍在，无候选 */
    np_b4_result_init(&g_r);
    np_b4_fixset_init(&g_f);
    CHECK(np_b4_collect(&g_r, &g_f, log, "gcc", fix_cb_bad, NULL) == NP_B4_OK);
    CHECK(g_r.n == 1);
    CHECK(g_f.n == 0);
    CHECK(g_r.ai_used == false);
}

int main(void)
{
    test_names();
    test_add_dedup();
    test_parse_formats();
    test_parse_edge();
    test_sort();
    test_context_and_ai();
    test_fail_closed();
    test_render();
    test_collect();
    printf("test_b4diag: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
