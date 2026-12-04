/* test_t8audit.c — T8 审计、许可与回滚单元测试（C99 / 无 UI）. */
#include "np_t8audit.h"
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

/* 大结构放静态区，避免 MSVC 1MB 默认栈溢出（账本约 1.5MB）。 */
static np_t8_ledger_t g_l;
static np_t8_ledger_t g_loaded;
static np_t8_rollback_t g_plan;
static char g_buf[NP_T8_MAX_RENDER];

/* ---------- 桩：时钟 / 注入回调 ---------- */
static int g_clock_calls = 0;
static void stub_clock(char *buf, size_t cap, void *user)
{
    (void)user;
    ++g_clock_calls;
    snprintf(buf, cap, "2026-11-30T08:00:%02dZ", g_clock_calls % 60);
}

static int g_tool_calls = 0;
static bool g_tool_ok = true;
static char g_tool_last[NP_T8_MAX_ID];
static char g_ver_last[NP_T8_MAX_VER];
static bool stub_tool(const char *tool_id, const char *version, void *user)
{
    (void)user;
    ++g_tool_calls;
    snprintf(g_tool_last, sizeof g_tool_last, "%s", tool_id ? tool_id : "");
    snprintf(g_ver_last, sizeof g_ver_last, "%s", version ? version : "");
    return g_tool_ok;
}

static np_t8_version_t make_ver(const char *ver, const char *lic, const char *sha)
{
    np_t8_version_t v;
    memset(&v, 0, sizeof v);
    snprintf(v.version, sizeof v.version, "%s", ver);
    snprintf(v.license, sizeof v.license, "%s", lic);
    snprintf(v.sha256, sizeof v.sha256, "%s", sha);
    snprintf(v.source, sizeof v.source, "https://example.invalid/pkg.tgz");
    snprintf(v.install_cmd, sizeof v.install_cmd, "local-install %s", ver);
    return v;
}

/* ---------- 状态与名称 ---------- */
static void test_names(void)
{
    CHECK(strcmp(np_t8_status_name(NP_T8_OK), "OK") == 0);
    CHECK(strcmp(np_t8_status_name(NP_T8_ERR_ARG), "ERR_ARG") == 0);
    CHECK(strcmp(np_t8_status_name(NP_T8_ERR_FULL), "ERR_FULL") == 0);
    CHECK(strcmp(np_t8_status_name(NP_T8_ERR_NOT_FOUND), "ERR_NOT_FOUND") == 0);
    CHECK(strcmp(np_t8_status_name(NP_T8_ERR_DUP), "ERR_DUP") == 0);
    CHECK(strcmp(np_t8_status_name(NP_T8_ERR_DENIED), "ERR_DENIED") == 0);
    CHECK(strcmp(np_t8_status_name(NP_T8_ERR_STALE), "ERR_STALE") == 0);
    CHECK(strcmp(np_t8_status_name(NP_T8_ERR_IO), "ERR_IO") == 0);
    CHECK(strcmp(np_t8_state_name(NP_T8_ENABLED), "enabled") == 0);
    CHECK(strcmp(np_t8_state_name(NP_T8_DISABLED), "disabled") == 0);
    CHECK(strcmp(np_t8_state_name(NP_T8_ROLLED_BACK), "rolled-back") == 0);
    CHECK(strcmp(np_t8_license_name(NP_T8_LIC_OK), "ok") == 0);
    CHECK(strcmp(np_t8_license_name(NP_T8_LIC_REVIEW), "needs-review") == 0);
    CHECK(strcmp(np_t8_license_name(NP_T8_LIC_BLOCKED), "blocked") == 0);
    CHECK(strcmp(np_t8_license_name(NP_T8_LIC_UNKNOWN), "unknown") == 0);
}

/* ---------- 许可证分级 ---------- */
static void test_license(void)
{
    CHECK(np_t8_check_license(NULL) == NP_T8_LIC_UNKNOWN);
    CHECK(np_t8_check_license("") == NP_T8_LIC_UNKNOWN);
    CHECK(np_t8_check_license("unknown-license") == NP_T8_LIC_UNKNOWN);
    CHECK(np_t8_check_license("MIT") == NP_T8_LIC_OK);
    CHECK(np_t8_check_license("Apache-2.0") == NP_T8_LIC_OK);
    CHECK(np_t8_check_license("BSD-2-Clause") == NP_T8_LIC_OK);
    CHECK(np_t8_check_license("GPL-2.0-with-classpath-exception") == NP_T8_LIC_REVIEW);
    CHECK(np_t8_check_license("AGPL-3.0") == NP_T8_LIC_REVIEW);
    CHECK(np_t8_check_license("LGPL-2.1") == NP_T8_LIC_REVIEW);
    CHECK(np_t8_check_license("SSPL-1.0") == NP_T8_LIC_BLOCKED);
    CHECK(np_t8_check_license("proprietary") == NP_T8_LIC_BLOCKED);
    /* 大小写不敏感 */
    CHECK(np_t8_check_license("mit") == NP_T8_LIC_OK);
    CHECK(np_t8_check_license("gpl") == NP_T8_LIC_REVIEW);
    CHECK(np_t8_check_license("sspl") == NP_T8_LIC_BLOCKED);
}

/* ---------- 版本链 / 去重 / 门禁 ---------- */
static void test_versions(void)
{
    np_t8_version_t v;
    np_t8_init(&g_l, "unit-test");
    CHECK(g_l.n == 0);
    CHECK(np_t8_find(&g_l, "ghidra") == NULL);
    CHECK(np_t8_add_version(&g_l, NULL, NULL, NULL, NULL) == NP_T8_ERR_ARG);

    /* 未知许可 → fail-closed 拒绝 */
    v = make_ver("1.0", "", "ABC");
    CHECK(np_t8_add_version(&g_l, "ghidra", &v, stub_clock, NULL) == NP_T8_ERR_DENIED);
    CHECK(g_l.n == 0);
    /* 禁止许可 → 拒绝 */
    v = make_ver("1.0", "SSPL", "ABC");
    CHECK(np_t8_add_version(&g_l, "ghidra", &v, stub_clock, NULL) == NP_T8_ERR_DENIED);
    CHECK(g_l.n == 0);

    /* 合法版本 */
    v = make_ver("10.0", "Apache-2.0", "AAA");
    CHECK(np_t8_add_version(&g_l, "ghidra", &v, stub_clock, NULL) == NP_T8_OK);
    CHECK(g_l.n == 1);
    CHECK(np_t8_find(&g_l, "ghidra") != NULL);
    CHECK(np_t8_find(&g_l, "nope") == NULL);
    CHECK(strcmp(np_t8_current_version(&g_l, "ghidra"), "10.0") == 0);
    CHECK(strcmp(np_t8_find(&g_l, "ghidra")->versions[0].license, "Apache-2.0") == 0);
    CHECK(np_t8_find(&g_l, "ghidra")->versions[0].license_level == NP_T8_LIC_OK);

    /* 重复版本 → ERR_DUP */
    CHECK(np_t8_add_version(&g_l, "ghidra", &v, stub_clock, NULL) == NP_T8_ERR_DUP);
    /* 升级到第二版本 */
    v = make_ver("11.0", "Apache-2.0", "BBB");
    v.candidate = true;
    CHECK(np_t8_add_version(&g_l, "ghidra", &v, stub_clock, NULL) == NP_T8_OK);
    CHECK(np_t8_find(&g_l, "ghidra")->n == 2);
    CHECK(strcmp(np_t8_current_version(&g_l, "ghidra"), "11.0") == 0);
    CHECK(np_t8_find(&g_l, "ghidra")->versions[1].candidate == true);
    CHECK(np_t8_find(&g_l, "ghidra")->state == NP_T8_ENABLED);
    /* 审计：2 条 install */
    CHECK(np_t8_audit_count(&g_l) == 2);
    CHECK(strcmp(np_t8_audit_at(&g_l, 0)->action, "install") == 0);
    CHECK(strcmp(np_t8_audit_at(&g_l, 1)->tool, "ghidra") == 0);
}

/* ---------- 一键停用 ---------- */
static void test_disable(void)
{
    bool applied = false;
    CHECK(np_t8_disable(&g_l, "nope", stub_tool, NULL, &applied) == NP_T8_ERR_NOT_FOUND);
    g_tool_calls = 0;
    g_tool_ok = false;
    CHECK(np_t8_disable(&g_l, "ghidra", stub_tool, NULL, &applied) == NP_T8_ERR_IO);
    CHECK(np_t8_find(&g_l, "ghidra")->state == NP_T8_ENABLED); /* 失败不改账本 */
    CHECK(applied == false);
    g_tool_ok = true;
    CHECK(np_t8_disable(&g_l, "ghidra", stub_tool, NULL, &applied) == NP_T8_OK);
    CHECK(applied == true);
    CHECK(g_tool_calls == 2);
    CHECK(strcmp(g_tool_last, "ghidra") == 0);
    CHECK(strcmp(g_ver_last, "11.0") == 0);
    CHECK(np_t8_find(&g_l, "ghidra")->state == NP_T8_DISABLED);
    /* 幂等 */
    CHECK(np_t8_disable(&g_l, "ghidra", stub_tool, NULL, &applied) == NP_T8_OK);
    CHECK(g_tool_calls == 2);
}

/* ---------- 回滚计划 + 乐观锁 ---------- */
static void test_rollback(void)
{
    bool applied = false;
    np_t8_version_t v;
    /* 最简单工具：只有一个版本 → 不可回滚 */
    v = make_ver("1.0", "MIT", "CCC");
    CHECK(np_t8_add_version(&g_l, "capstone", &v, stub_clock, NULL) == NP_T8_OK);
    CHECK(np_t8_plan_rollback(&g_l, "capstone", &g_plan) == NP_T8_OK);
    CHECK(g_plan.candidate == true);
    CHECK(g_plan.executable == false);
    CHECK(g_plan.nsteps == 0);
    CHECK(np_t8_apply_rollback(&g_l, &g_plan, stub_tool, NULL, &applied) == NP_T8_ERR_ARG);

    /* ghidra 两个版本 → 可回滚 11.0 → 10.0 */
    CHECK(np_t8_plan_rollback(&g_l, "ghidra", &g_plan) == NP_T8_OK);
    CHECK(g_plan.executable == true);
    CHECK(g_plan.from_index == 1);
    CHECK(strcmp(g_plan.from_version, "11.0") == 0);
    CHECK(strcmp(g_plan.to_version, "10.0") == 0);
    CHECK(g_plan.nsteps == 3);

    /* 注入回调失败 → 账本不变 */
    g_tool_ok = false;
    g_tool_calls = 0;
    CHECK(np_t8_apply_rollback(&g_l, &g_plan, stub_tool, NULL, &applied) == NP_T8_ERR_IO);
    CHECK(np_t8_find(&g_l, "ghidra")->current == 1);
    CHECK(strcmp(np_t8_current_version(&g_l, "ghidra"), "11.0") == 0);

    /* 成功回滚 */
    g_tool_ok = true;
    CHECK(np_t8_apply_rollback(&g_l, &g_plan, stub_tool, NULL, &applied) == NP_T8_OK);
    CHECK(applied == true);
    CHECK(strcmp(g_ver_last, "10.0") == 0);
    CHECK(np_t8_find(&g_l, "ghidra")->current == 0);
    CHECK(np_t8_find(&g_l, "ghidra")->state == NP_T8_ROLLED_BACK);
    CHECK(strcmp(np_t8_current_version(&g_l, "ghidra"), "10.0") == 0);

    /* 乐观锁：旧计划再次 apply → STALE */
    CHECK(np_t8_apply_rollback(&g_l, &g_plan, stub_tool, NULL, &applied) == NP_T8_ERR_STALE);
}

/* ---------- 审计环形缓冲（溢出边界） ---------- */
static void test_audit(void)
{
    int i, before;
    np_t8_version_t v;
    np_t8_init(&g_l, "ring-test");
    /* 单工具版本链上限 NP_T8_MAX_VERSIONS，故用多工具累计审计事件。 */
    for (i = 0; i < NP_T8_MAX_AUDIT + 10; ++i) {
        char ver[16], tool[24];
        snprintf(ver, sizeof ver, "v%d", i % NP_T8_MAX_VERSIONS);
        snprintf(tool, sizeof tool, "t%d", i / NP_T8_MAX_VERSIONS);
        v = make_ver(ver, "MIT", "SHA");
        CHECK(np_t8_add_version(&g_l, tool, &v, NULL, NULL) == NP_T8_OK);
    }
    before = np_t8_audit_count(&g_l);
    CHECK(before == NP_T8_MAX_AUDIT);
    CHECK(np_t8_audit_at(&g_l, 0) != NULL);
    CHECK(np_t8_audit_at(&g_l, -1) == NULL);
    CHECK(np_t8_audit_at(&g_l, before) == NULL);
}

/* ---------- 持久化往返 ---------- */
static void test_persistence(void)
{
    const char *path = "build-msvc/t8_ledger.ini";
    MKDIR("build-msvc"); /* save 不创建父目录；CI 干净树无此目录 */
    np_t8_version_t v;
    /* 构造干净账本：两工具、多版本、停用、回滚、审计 */
    np_t8_init(&g_l, "persist-test");
    v = make_ver("1.0", "MIT", "SHA1");
    CHECK(np_t8_add_version(&g_l, "ghidra", &v, stub_clock, NULL) == NP_T8_OK);
    v = make_ver("2.0", "Apache-2.0", "SHA2");
    v.install_cmd[0] = '\0';  /* 空命令字段：验证往返不对称坑 */
    CHECK(np_t8_add_version(&g_l, "ghidra", &v, stub_clock, NULL) == NP_T8_OK);
    v = make_ver("6.0", "BSD-3-Clause", "SHA3");
    CHECK(np_t8_add_version(&g_l, "capstone", &v, stub_clock, NULL) == NP_T8_OK);
    g_tool_ok = true;
    CHECK(np_t8_disable(&g_l, "capstone", stub_tool, NULL, NULL) == NP_T8_OK);
    CHECK(np_t8_plan_rollback(&g_l, "ghidra", &g_plan) == NP_T8_OK);
    CHECK(np_t8_apply_rollback(&g_l, &g_plan, stub_tool, NULL, NULL) == NP_T8_OK);

    CHECK(np_t8_save(&g_l, path) == NP_T8_OK);
    CHECK(np_t8_load(&g_loaded, path) == NP_T8_OK);
    CHECK(g_loaded.n == 2);
    CHECK(strcmp(g_loaded.source, "persist-test") == 0);
    {
        const np_t8_tool_t *t = np_t8_find(&g_loaded, "ghidra");
        CHECK(t != NULL);
        CHECK(t && t->n == 2);
        CHECK(t && t->current == 0);
        CHECK(t && t->state == NP_T8_ROLLED_BACK);
        CHECK(t && strcmp(t->versions[0].version, "1.0") == 0);
        CHECK(t && strcmp(t->versions[1].version, "2.0") == 0);
        CHECK(t && t->versions[1].install_cmd[0] == '\0');
        CHECK(t && strcmp(t->versions[1].source, "https://example.invalid/pkg.tgz") == 0);
    }
    {
        const np_t8_tool_t *t = np_t8_find(&g_loaded, "capstone");
        CHECK(t != NULL);
        CHECK(t && t->state == NP_T8_DISABLED);
    }
    CHECK(g_loaded.naudit == np_t8_audit_count(&g_l));

    /* 坏文件：load 失败且不改原账本 */
    CHECK(np_t8_load(&g_loaded, "build-msvc/no-such-ledger.ini") == NP_T8_ERR_IO);
    CHECK(g_loaded.n == 2);
}

/* ---------- 渲染 ---------- */
static void test_render(void)
{
    int n = np_t8_render(&g_loaded, g_buf, sizeof g_buf);
    CHECK(n > 0);
    CHECK(g_buf[0] == '#');
    CHECK(strstr(g_buf, "persist-test") != NULL);
    CHECK(strstr(g_buf, "ghidra") != NULL);
    CHECK(strstr(g_buf, "rolled-back") != NULL);
    CHECK(strstr(g_buf, "disabled") != NULL);
    CHECK(strstr(g_buf, "ok") != NULL);   /* 许可等级字符串 */
    CHECK(np_t8_render(NULL, g_buf, sizeof g_buf) == 0);
    CHECK(np_t8_render(&g_l, NULL, 0) == 0);
}

/* ---------- fail-closed 边界 ---------- */
static void test_fail_closed(void)
{
    np_t8_init(NULL, NULL);   /* void：安全返回 */
    CHECK(np_t8_find(NULL, "x") == NULL);
    CHECK(np_t8_disable(NULL, "x", NULL, NULL, NULL) == NP_T8_ERR_ARG);
    CHECK(np_t8_plan_rollback(NULL, "x", &g_plan) == NP_T8_ERR_ARG);
    CHECK(np_t8_plan_rollback(&g_l, "x", NULL) == NP_T8_ERR_ARG);
    CHECK(np_t8_apply_rollback(NULL, &g_plan, NULL, NULL, NULL) == NP_T8_ERR_ARG);
    CHECK(np_t8_save(NULL, "x") == NP_T8_ERR_ARG);
    CHECK(np_t8_load(NULL, "x") == NP_T8_ERR_ARG);
    CHECK(np_t8_audit_count(NULL) == 0);
    CHECK(np_t8_audit_at(NULL, 0) == NULL);
    CHECK(np_t8_current_version(NULL, "x") == NULL);
}

int main(void)
{
    test_names();
    test_license();
    test_versions();
    test_disable();
    test_rollback();
    test_audit();
    test_persistence();
    test_render();
    test_fail_closed();
    printf("T8 audit: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
