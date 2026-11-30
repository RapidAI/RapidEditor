/* test_aitool.c — T6 AI 工具选择与计划卡单元测试（C99 / 无 UI）. */
#include "np_aitool.h"
#include <stdio.h>
#include <string.h>

static int checks = 0, failures = 0;
#define CHECK(c) do { checks++; if (!(c)) { \
    printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

static np_aitool_plan_t g_plan;
static char g_buf[NP_AT_MAX_RENDER];

static np_platform_t make_platform(void)
{
    np_platform_t p;
    memset(&p, 0, sizeof p);
    p.os = NP_OS_WINDOWS;
    p.arch = NP_ARCH_X64;
    p.pointer_bits = 64;
    p.has_jdk = true;
    p.has_capstone_v6 = true;
    return p;
}

static void make_cands(np_aitool_candidates_t *c)
{
    np_aitool_candidates_init(c);
    (void)np_aitool_candidates_add(c, "bundled-capstone", NP_TI_TIER_BUNDLED,
                                   false, true, "内置反汇编");
    (void)np_aitool_candidates_add(c, "ghidra", NP_TI_TIER_INSTALLED,
                                   true, true, "官方包+JDK");
    (void)np_aitool_candidates_add(c, "objdump", NP_TI_TIER_SYSTEM,
                                   false, true, "系统 PATH");
}

/* AI 回调：返回有效决策 */
static bool ai_ok(const char *ctx, char *out, size_t cap, void *user)
{
    (void)ctx; (void)user;
    snprintf(out, cap, "ghidra | AI 判断需要伪代码，选 Ghidra | 88");
    return true;
}

/* AI 回调：白名单外工具（fail-closed） */
static bool ai_badtool(const char *ctx, char *out, size_t cap, void *user)
{
    (void)ctx; (void)user;
    snprintf(out, cap, "evil-tool | 不在白名单 | 99");
    return true;
}

/* AI 回调：格式非法 */
static bool ai_malformed(const char *ctx, char *out, size_t cap, void *user)
{
    (void)ctx; (void)user;
    snprintf(out, cap, "no-pipe-here");
    return true;
}

/* AI 回调：不可用 */
static bool ai_unavailable(const char *ctx, char *out, size_t cap, void *user)
{
    (void)ctx; (void)out; (void)cap; (void)user;
    return false;
}

static void test_status_names(void)
{
    CHECK(strcmp(np_aitool_status_name(NP_AT_OK), "OK") == 0);
    CHECK(strcmp(np_aitool_status_name(NP_AT_ERR_ARG), "ERR_ARG") == 0);
    CHECK(strcmp(np_aitool_status_name(NP_AT_ERR_FULL), "ERR_FULL") == 0);
    CHECK(strcmp(np_aitool_status_name(NP_AT_ERR_NOCAND), "ERR_NOCAND") == 0);
    CHECK(strcmp(np_aitool_status_name(NP_AT_ERR_NOGRANT), "ERR_NOGRANT") == 0);
    CHECK(strcmp(np_aitool_status_name((np_aitool_status_t)99), "?") == 0);
    CHECK(strcmp(np_aitool_source_name(NP_AT_SRC_RULE), "rule") == 0);
    CHECK(strcmp(np_aitool_source_name(NP_AT_SRC_AI), "ai") == 0);
    CHECK(strcmp(np_aitool_source_name(NP_AT_SRC_NONE), "none") == 0);
}

static void test_candidates(void)
{
    np_aitool_candidates_t c;
    np_aitool_candidates_init(&c);
    CHECK(c.n == 0);
    CHECK(np_aitool_candidates_add(&c, "ghidra", NP_TI_TIER_INSTALLED, true, true, "x") == NP_AT_OK);
    CHECK(c.n == 1);
    CHECK(np_aitool_candidates_add(&c, "ghidra", NP_TI_TIER_SYSTEM, false, true, "y") == NP_AT_OK);
    CHECK(c.n == 1);  /* 去重更新 */
    CHECK(c.items[0].tier == NP_TI_TIER_SYSTEM);
    CHECK(strcmp(c.items[0].detail, "y") == 0);
    CHECK(np_aitool_candidates_add(NULL, "x", NP_TI_TIER_BUNDLED, false, true, NULL) == NP_AT_ERR_ARG);
    CHECK(np_aitool_candidates_add(&c, "", NP_TI_TIER_BUNDLED, false, true, NULL) == NP_AT_ERR_ARG);
    /* 容量 */
    {
        int i;
        for (i = c.n; i < NP_AT_MAX_CANDIDATES; i++) {
            char nm[32];
            snprintf(nm, sizeof nm, "t%d", i);
            (void)np_aitool_candidates_add(&c, nm, NP_TI_TIER_BUNDLED, false, true, NULL);
        }
        CHECK(c.n == NP_AT_MAX_CANDIDATES);
        CHECK(np_aitool_candidates_add(&c, "overflow", NP_TI_TIER_BUNDLED, false, true, NULL) == NP_AT_ERR_FULL);
    }
}

static void test_build_context(void)
{
    np_platform_t plat = make_platform();
    np_aitool_candidates_t c;
    np_ti_pick_t rule;
    make_cands(&c);
    memset(&rule, 0, sizeof rule);
    rule.tier = NP_TI_TIER_INSTALLED;
    snprintf(rule.tool_id, sizeof rule.tool_id, "ghidra");
    snprintf(rule.reason, sizeof rule.reason, "需要伪代码");

    CHECK(np_aitool_build_context(&plat, "decompile", NP_ARCH_X64, &c, &rule,
                                  g_buf, sizeof g_buf) > 0);
    CHECK(strstr(g_buf, "decompile") != NULL);
    CHECK(strstr(g_buf, "x86-64") != NULL);  /* np_arch_name(NP_ARCH_X64) */
    CHECK(strstr(g_buf, "ghidra") != NULL);
    CHECK(strstr(g_buf, "规则候选") != NULL);
    CHECK(strstr(g_buf, "白名单候选") != NULL);
    CHECK(strstr(g_buf, "无二进制字节") != NULL);
    CHECK(np_aitool_build_context(NULL, NULL, NP_ARCH_ARM64, &c, NULL, g_buf, sizeof g_buf) > 0);
    CHECK(np_aitool_build_context(&plat, "x", NP_ARCH_X64, &c, &rule, NULL, 0) == -1);
}

static void test_rule_decision_granted(void)
{
    np_platform_t plat = make_platform();
    np_aitool_candidates_t c;
    np_ti_pick_t rule;
    make_cands(&c);
    memset(&rule, 0, sizeof rule);
    rule.tier = NP_TI_TIER_INSTALLED;
    snprintf(rule.tool_id, sizeof rule.tool_id, "ghidra");
    snprintf(rule.reason, sizeof rule.reason, "规则选 Ghidra");

    CHECK(np_aitool_decide(&plat, "decompile", NP_ARCH_X64, &c, &rule,
                           true, NULL, NULL, "sample.bin", &g_plan) == NP_AT_OK);
    CHECK(strcmp(g_plan.chosen_tool, "ghidra") == 0);
    CHECK(g_plan.source_kind == NP_AT_SRC_RULE);
    CHECK(strcmp(g_plan.reason, "规则选 Ghidra") == 0);
    CHECK(g_plan.conf == 60);
    CHECK(g_plan.candidate == true);
    CHECK(g_plan.total_granted == true);
    CHECK(g_plan.needs_grant == false);
    CHECK(g_plan.ai_used == false);
    CHECK(np_aitool_executable(&g_plan) == true);
    /* 步骤：已授权检查 + 安装 + 调用（ghidra need_install=true） */
    CHECK(g_plan.nsteps == 3);
    CHECK(strstr(g_plan.steps[0].title, "授权") != NULL);
    CHECK(g_plan.steps[0].status == NP_AT_PLAN_DONE);
    CHECK(strstr(g_plan.steps[1].title, "准备工具链") != NULL);
    CHECK(strstr(g_plan.steps[1].detail, "ghidra") != NULL);
    CHECK(strstr(g_plan.steps[1].detail, "隔离目录") != NULL);
    CHECK(g_plan.steps[1].action == 1);
    CHECK(strstr(g_plan.steps[2].title, "执行分析") != NULL);
    CHECK(g_plan.steps[2].action == 2);
    CHECK(strstr(g_plan.note, "T3/T4") != NULL);
}

static void test_no_grant_failclosed(void)
{
    np_platform_t plat = make_platform();
    np_aitool_candidates_t c;
    make_cands(&c);
    CHECK(np_aitool_decide(&plat, "decompile", NP_ARCH_X64, &c, NULL,
                           false, NULL, NULL, NULL, &g_plan) == NP_AT_ERR_NOGRANT);
    CHECK(g_plan.needs_grant == true);
    CHECK(g_plan.total_granted == false);
    CHECK(np_aitool_executable(&g_plan) == false);
    CHECK(g_plan.nsteps >= 2);  /* 授权步骤 + 调用步骤（无 rule 时选 bundled-capstone，不需安装） */
    CHECK(strstr(g_plan.steps[0].title, "首次总授权") != NULL);
    CHECK(g_plan.steps[0].status == NP_AT_PLAN_PENDING);
}

static void test_ai_decision(void)
{
    np_platform_t plat = make_platform();
    np_aitool_candidates_t c;
    make_cands(&c);
    CHECK(np_aitool_decide(&plat, "decompile", NP_ARCH_X64, &c, NULL,
                           true, ai_ok, NULL, "s", &g_plan) == NP_AT_OK);
    CHECK(g_plan.ai_used == true);
    CHECK(g_plan.ai_rejected == false);
    CHECK(g_plan.source_kind == NP_AT_SRC_AI);
    CHECK(strcmp(g_plan.chosen_tool, "ghidra") == 0);
    CHECK(strcmp(g_plan.reason, "AI 判断需要伪代码，选 Ghidra") == 0);
    CHECK(g_plan.conf == 88);
}

static void test_ai_failclosed(void)
{
    np_platform_t plat = make_platform();
    np_aitool_candidates_t c;
    make_cands(&c);
    /* 白名单外工具 -> 拒绝，保持规则选择 */
    CHECK(np_aitool_decide(&plat, "decompile", NP_ARCH_X64, &c, NULL,
                           true, ai_badtool, NULL, "s", &g_plan) == NP_AT_OK);
    CHECK(g_plan.ai_rejected == true);
    CHECK(g_plan.source_kind == NP_AT_SRC_RULE);
    CHECK(strcmp(g_plan.chosen_tool, "bundled-capstone") == 0);  /* 首个架构支持候选 */
    CHECK(g_plan.nsteps >= 1);
    {
        int i, found = 0;
        for (i = 0; i < g_plan.nsteps; i++)
            if (strstr(g_plan.steps[i].title, "AI 决策未采纳") != NULL) found = 1;
        CHECK(found == 1);
    }
    /* 格式非法 -> 拒绝 */
    CHECK(np_aitool_decide(&plat, "decompile", NP_ARCH_X64, &c, NULL,
                           true, ai_malformed, NULL, "s", &g_plan) == NP_AT_OK);
    CHECK(g_plan.ai_rejected == true);
    CHECK(g_plan.source_kind == NP_AT_SRC_RULE);
    /* 回调不可用 -> 拒绝 */
    CHECK(np_aitool_decide(&plat, "decompile", NP_ARCH_X64, &c, NULL,
                           true, ai_unavailable, NULL, "s", &g_plan) == NP_AT_OK);
    CHECK(g_plan.ai_rejected == true);
    CHECK(g_plan.ai_used == false);
}

static void test_apply_ai(void)
{
    np_aitool_candidates_t c;
    make_cands(&c);
    CHECK(np_aitool_decide(NULL, "x", NP_ARCH_X64, &c, NULL, true, NULL, NULL, "s", &g_plan) == NP_AT_OK);
    CHECK(np_aitool_apply_ai(&g_plan, &c, "objdump | 快速反汇编 | 70") == true);
    CHECK(strcmp(g_plan.chosen_tool, "objdump") == 0);
    CHECK(g_plan.conf == 70);
    CHECK(g_plan.source_kind == NP_AT_SRC_AI);
    /* 越界置信度钳制 */
    CHECK(np_aitool_apply_ai(&g_plan, &c, "ghidra | r | 999") == true);
    CHECK(g_plan.conf == 100);
    /* 非法：白名单外 / 空 / 无管道 */
    CHECK(np_aitool_apply_ai(&g_plan, &c, "evil | r | 50") == false);
    CHECK(strcmp(g_plan.chosen_tool, "ghidra") == 0);  /* 失败不改 out */
    CHECK(np_aitool_apply_ai(&g_plan, &c, "") == false);
    CHECK(np_aitool_apply_ai(&g_plan, &c, "bad") == false);
    CHECK(np_aitool_apply_ai(NULL, &c, "ghidra | r | 50") == false);
    CHECK(np_aitool_apply_ai(&g_plan, NULL, "ghidra | r | 50") == false);
}

static void test_no_candidates(void)
{
    np_platform_t plat = make_platform();
    np_aitool_candidates_t c;
    np_aitool_candidates_init(&c);
    CHECK(np_aitool_decide(&plat, "x", NP_ARCH_X64, &c, NULL, true, NULL, NULL, "s", &g_plan) == NP_AT_ERR_NOCAND);
    CHECK(g_plan.nsteps == 1);
    CHECK(g_plan.steps[0].status == NP_AT_PLAN_FAILED);
    CHECK(np_aitool_decide(&plat, "x", NP_ARCH_X64, NULL, NULL, true, NULL, NULL, "s", &g_plan) == NP_AT_ERR_NOCAND);
    CHECK(np_aitool_decide(NULL, "x", NP_ARCH_X64, &c, NULL, true, NULL, NULL, "s", NULL) == NP_AT_ERR_ARG);
}

static void test_arch_mismatch(void)
{
    np_platform_t plat = make_platform();
    np_aitool_candidates_t c;
    np_aitool_candidates_init(&c);
    /* 仅有一个架构不支持的候选 -> fail-closed */
    (void)np_aitool_candidates_add(&c, "oldtool", NP_TI_TIER_SYSTEM, false, false, "不支持 ARM64");
    CHECK(np_aitool_decide(&plat, "disasm", NP_ARCH_ARM64, &c, NULL, true, NULL, NULL, "s", &g_plan) == NP_AT_ERR_NOCAND);
}

static void test_render(void)
{
    np_platform_t plat = make_platform();
    np_aitool_candidates_t c;
    np_ti_pick_t rule;
    make_cands(&c);
    memset(&rule, 0, sizeof rule);
    snprintf(rule.tool_id, sizeof rule.tool_id, "ghidra");
    snprintf(rule.reason, sizeof rule.reason, "需要伪代码");
    CHECK(np_aitool_decide(&plat, "decompile", NP_ARCH_X64, &c, &rule,
                           true, ai_ok, NULL, "sample.bin", &g_plan) == NP_AT_OK);
    CHECK(np_aitool_render(&g_plan, g_buf, sizeof g_buf) > 0);
    CHECK(strstr(g_buf, "# T6 AI 工具选择与计划卡报告") != NULL);
    CHECK(strstr(g_buf, "## 决策") != NULL);
    CHECK(strstr(g_buf, "ghidra") != NULL);
    CHECK(strstr(g_buf, "AI") != NULL);
    CHECK(strstr(g_buf, "来源：ai") != NULL);
    CHECK(strstr(g_buf, "88/100") != NULL);
    CHECK(strstr(g_buf, "## 计划步骤") != NULL);
    CHECK(strstr(g_buf, "## Provenance") != NULL);
    CHECK(strstr(g_buf, "sample.bin") != NULL);
    CHECK(strstr(g_buf, "候选·待确认") != NULL);
    CHECK(np_aitool_render(NULL, g_buf, sizeof g_buf) == -1);
    CHECK(np_aitool_render(&g_plan, NULL, 0) == -1);
}

static void test_step_cap(void)
{
    np_platform_t plat = make_platform();
    np_aitool_candidates_t c;
    make_cands(&c);
    /* 未授权 + AI 拒绝 → 授权/调用/AI拒绝 = 3 步（bundled 不需安装），未到上限 8 */
    CHECK(np_aitool_decide(&plat, "decompile", NP_ARCH_X64, &c, NULL,
                           false, ai_badtool, NULL, "s", &g_plan) == NP_AT_ERR_NOGRANT);
    CHECK(g_plan.nsteps == 3);
    CHECK(g_plan.truncated == false);
    CHECK(np_aitool_executable(&g_plan) == false);
}

int main(void)
{
    test_status_names();
    test_candidates();
    test_build_context();
    test_rule_decision_granted();
    test_no_grant_failclosed();
    test_ai_decision();
    test_ai_failclosed();
    test_apply_ai();
    test_no_candidates();
    test_arch_mismatch();
    test_render();
    test_step_cap();
    printf("T6 tests: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
