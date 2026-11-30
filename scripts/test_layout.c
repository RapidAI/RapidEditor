/* test_layout.c — D4 自适应布局数据层单测。
 * 覆盖：断点边界/优先级裁决/宽度预算折叠/侧栏占位/fail-closed/比例钳制/
 * 面板名/决策摘要截断保护/单行配置往返与损坏输入整体拒绝。
 * runIn = repo（无文件 IO）。
 */
#include "np_layout.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static int checks = 0, fails = 0;
#define CHECK(x) do { ++checks; if (!(x)) { \
    printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); ++fails; } } while (0)

/* ------------------------------------------------- 默认配置 -- */
static void test_cfg_init(void)
{
    np_layout_cfg_t c;
    np_layout_cfg_init(&c);
    CHECK(c.compact_th == 900 && c.medium_th == 1400);
    CHECK(c.sidebar_reserve == 175 && c.dock_reserve == 260);
    CHECK(c.auto_apply == 0);
    np_layout_cfg_init(NULL);             /* 不得崩 */
}

/* ------------------------------------------------- 断点边界 -- */
static void test_breakpoints(void)
{
    np_layout_cfg_t c;
    np_layout_plan_t p;
    np_layout_cfg_init(&c);

    CHECK(np_layout_plan(&c, 899, NP_LAY_P_AI, &p));
    CHECK(p.bp == NP_LAY_BP_COMPACT && p.rank_cap == 2);
    CHECK(np_layout_plan(&c, 900, NP_LAY_P_AI, &p));
    CHECK(p.bp == NP_LAY_BP_MEDIUM && p.rank_cap == 6);
    CHECK(np_layout_plan(&c, 1399, NP_LAY_P_AI, &p));
    CHECK(p.bp == NP_LAY_BP_MEDIUM);
    CHECK(np_layout_plan(&c, 1400, NP_LAY_P_AI, &p));
    CHECK(p.bp == NP_LAY_BP_WIDE && p.rank_cap == NP_LAY_PANEL_COUNT);
    CHECK(np_layout_plan(&c, 4000, NP_LAY_P_AI, &p));
    CHECK(p.bp == NP_LAY_BP_WIDE);
}

/* ------------------------------------------------- 优先级裁决 -- */
static void test_priority(void)
{
    np_layout_cfg_t c;
    np_layout_plan_t p;
    unsigned act;
    np_layout_cfg_init(&c);

    /* 宽屏三面板竞争：AI 优先级最高胜出，其余折叠；互斥链只显示一个。 */
    act = NP_LAY_P_AI | NP_LAY_P_RAG | NP_LAY_P_MM;
    CHECK(np_layout_plan(&c, 1600, act, &p));
    CHECK(p.visible == NP_LAY_P_AI);
    CHECK(p.folded == (NP_LAY_P_RAG | NP_LAY_P_MM));
    CHECK(p.rank == 0 && p.budget == 1200);
    CHECK(p.ratio > 0.71f && p.ratio < 0.73f);

    /* 没有 AI 时 RAG 胜出（按面板表顺序，不按 bit 数值）。 */
    act = NP_LAY_P_MM | NP_LAY_P_RAG | NP_LAY_P_C4;
    CHECK(np_layout_plan(&c, 1600, act, &p));
    CHECK(p.visible == NP_LAY_P_C4);
    CHECK(p.rank == 0);
    CHECK(p.folded == (NP_LAY_P_MM | NP_LAY_P_RAG));

    /* 激活集为空：合法的「仅工作区」。 */
    CHECK(np_layout_plan(&c, 1600, 0, &p));
    CHECK(p.visible == 0 && p.folded == 0 && p.rank == -1);
    CHECK(p.ratio == 1.0f);

    /* 全部激活：宽屏也只显示一个，13 项折叠。 */
    CHECK(np_layout_plan(&c, 1600, NP_LAY_PANEL_ALL, &p));
    CHECK(p.visible == NP_LAY_P_AI);
    CHECK(p.folded == (NP_LAY_PANEL_ALL & ~NP_LAY_P_AI));
}

/* ------------------------------------------------- 断点上限 -- */
static void test_rank_cap(void)
{
    np_layout_cfg_t c;
    np_layout_plan_t p;
    np_layout_cfg_init(&c);

    /* COMPACT 只允许前 2 高优：AI 胜出，其余（含第 3 的计划）全折叠。 */
    CHECK(np_layout_plan(&c, 800, NP_LAY_P_AI | NP_LAY_P_PLAN | NP_LAY_P_B4, &p));
    CHECK(p.bp == NP_LAY_BP_COMPACT && p.rank_cap == 2);
    CHECK(p.visible == NP_LAY_P_AI && p.rank == 0);
    CHECK(p.folded == (NP_LAY_P_PLAN | NP_LAY_P_B4));

    /* 高优面板放不下时，由下一个能放下的接手（不硬塞）。 */
    c.dock_reserve = 350;
    CHECK(np_layout_plan(&c, 800, NP_LAY_P_AI | NP_LAY_P_SIDEBAR, &p));
    CHECK(p.visible == 0);                 /* 侧栏占位后预算 225 < 350 */
    CHECK(p.folded == (NP_LAY_P_AI | NP_LAY_P_SIDEBAR));

    c.dock_reserve = 100;
    CHECK(np_layout_plan(&c, 800, NP_LAY_P_AI | NP_LAY_P_SIDEBAR, &p));
    /* 预算 225 < AI min 320，但 ≥ 侧栏 min 175 → 由侧栏接手。 */
    CHECK(p.visible == NP_LAY_P_SIDEBAR);
    CHECK(p.folded == NP_LAY_P_AI);
}

/* ------------------------------------------------- 侧栏占位 -- */
static void test_sidebar(void)
{
    np_layout_cfg_t c;
    np_layout_plan_t p;
    np_layout_cfg_init(&c);

    CHECK(np_layout_plan(&c, 1000, NP_LAY_P_RAG, &p));
    CHECK(p.budget == 600);
    CHECK(np_layout_plan(&c, 1000, NP_LAY_P_RAG | NP_LAY_P_SIDEBAR, &p));
    CHECK(p.budget == 425);
    CHECK(p.visible == NP_LAY_P_RAG);      /* 425 ≥ RAG min 320 */
    CHECK(p.folded == NP_LAY_P_SIDEBAR);   /* 互斥链只留一个 */

    /* 侧栏优先级最低：没有其它面板时它自己可以胜出。 */
    CHECK(np_layout_plan(&c, 1000, NP_LAY_P_SIDEBAR, &p));
    CHECK(p.visible == NP_LAY_P_SIDEBAR && p.folded == 0);
}

/* ------------------------------------------------- fail-closed -- */
static void test_reject(void)
{
    np_layout_cfg_t c;
    np_layout_plan_t p, sentinel;
    np_layout_cfg_init(&c);
    memset(&sentinel, 0x5A, sizeof sentinel);
    p = sentinel;

    CHECK(!np_layout_plan(NULL, 1600, NP_LAY_P_AI, &p));
    CHECK(memcmp(&p, &sentinel, sizeof p) == 0);
    p = sentinel;
    CHECK(!np_layout_plan(&c, 0, NP_LAY_P_AI, &p));
    CHECK(memcmp(&p, &sentinel, sizeof p) == 0);
    CHECK(!np_layout_plan(&c, -1, NP_LAY_P_AI, &p));
    CHECK(!np_layout_plan(&c, 100001, NP_LAY_P_AI, &p));
    CHECK(!np_layout_plan(&c, 1600, 1u << 14, &p));          /* 未知面板位 */
    CHECK(!np_layout_plan(&c, 1600, 0xFFFFFFFFu, &p));
    CHECK(!np_layout_plan(&c, 1600, NP_LAY_P_AI, NULL));

    c.compact_th = 0;
    CHECK(!np_layout_plan(&c, 1600, NP_LAY_P_AI, &p));
    np_layout_cfg_init(&c);
    c.medium_th = c.compact_th;
    CHECK(!np_layout_plan(&c, 1600, NP_LAY_P_AI, &p));
    np_layout_cfg_init(&c);
    c.auto_apply = 2;
    CHECK(!np_layout_plan(&c, 1600, NP_LAY_P_AI, &p));
}

/* ------------------------------------------------- 比例钳制 -- */
static void test_clamp(void)
{
    /* 常规：0.72 落在 [320/1600, 1-400/1600] 内，原样返回。 */
    CHECK(fabsf(np_layout_clamp_ratio(0.72f, 320.0f, 400.0f, 1600.0f)
                - 0.72f) < 1e-6f);
    /* 越界：向两侧 clamp。 */
    CHECK(fabsf(np_layout_clamp_ratio(0.01f, 320.0f, 400.0f, 1600.0f)
                - 0.2f) < 1e-6f);
    CHECK(fabsf(np_layout_clamp_ratio(0.99f, 320.0f, 400.0f, 1600.0f)
                - 0.75f) < 1e-6f);
    /* 极窄 avail → 0.02..0.98 clamp。 */
    CHECK(fabsf(np_layout_clamp_ratio(0.5f, 1.0f, 1.0f, 100.0f)
                - 0.5f) < 1e-6f);
    CHECK(fabsf(np_layout_clamp_ratio(0.001f, 0.0f, 0.0f, 100.0f)
                - 0.02f) < 1e-6f);
    CHECK(fabsf(np_layout_clamp_ratio(0.999f, 0.0f, 0.0f, 100.0f)
                - 0.98f) < 1e-6f);
    /* min1+min2 超界 / NaN / 非法 → 0.5 fail-closed。 */
    CHECK(fabsf(np_layout_clamp_ratio(0.72f, 300.0f, 300.0f, 500.0f)
                - 0.5f) < 1e-6f);
    CHECK(fabsf(np_layout_clamp_ratio(NAN, 320.0f, 400.0f, 1600.0f)
                - 0.5f) < 1e-6f);
    CHECK(fabsf(np_layout_clamp_ratio(INFINITY, 320.0f, 400.0f, 1600.0f)
                - 0.5f) < 1e-6f);
    CHECK(fabsf(np_layout_clamp_ratio(0.72f, -1.0f, 400.0f, 1600.0f)
                - 0.5f) < 1e-6f);
    CHECK(fabsf(np_layout_clamp_ratio(0.72f, 320.0f, 400.0f, 0.0f)
                - 0.5f) < 1e-6f);
}

/* ------------------------------------------------- 名字与摘要 -- */
static void test_render(void)
{
    np_layout_cfg_t c;
    np_layout_plan_t p;
    char buf[NP_LAY_PLAN_CAP];
    np_layout_cfg_init(&c);

    CHECK(strcmp(np_layout_panel_name(0), "(none)") == 0);
    CHECK(strcmp(np_layout_panel_name(NP_LAY_P_AI), "AI 助手") == 0);
    CHECK(strcmp(np_layout_panel_name(NP_LAY_PANEL_ALL), "?") == 0);
    CHECK(strcmp(np_layout_panel_name(1u << 20), "?") == 0);

    CHECK(np_layout_plan(&c, 1600, NP_LAY_P_RAG | NP_LAY_P_AI, &p));
    CHECK(np_layout_plan_render(&p, buf, sizeof buf));
    CHECK(strstr(buf, "WIDE") != NULL);
    CHECK(strstr(buf, "1600") != NULL);
    CHECK(strstr(buf, "AI") != NULL);
    CHECK(strstr(buf, "折叠 1 项") != NULL);
    CHECK(strstr(buf, "0.72") != NULL);

    CHECK(!np_layout_plan_render(&p, buf, 8)); /* 缓冲不足整条拒绝 */
    CHECK(buf[0] == '\0');
    CHECK(!np_layout_plan_render(NULL, buf, sizeof buf));
    CHECK(!np_layout_plan_render(&p, NULL, sizeof buf));
    CHECK(!np_layout_plan_render(&p, buf, 0));
}

/* ------------------------------------------------- 配置序列化 -- */
static void test_cfg_io(void)
{
    np_layout_cfg_t c, r;
    char buf[NP_LAY_CFG_SAVE_CAP];
    np_layout_cfg_init(&c);
    c.compact_th = 1024;
    c.medium_th = 1536;
    c.sidebar_reserve = 200;
    c.dock_reserve = 300;
    c.auto_apply = 1;

    CHECK(np_layout_cfg_save(&c, buf, sizeof buf));
    CHECK(strcmp(buf, "1024|1536|200|300|1") == 0);
    memset(&r, 0, sizeof r);
    CHECK(np_layout_cfg_load(&r, buf));
    CHECK(r.compact_th == 1024 && r.medium_th == 1536);
    CHECK(r.sidebar_reserve == 200 && r.dock_reserve == 300);
    CHECK(r.auto_apply == 1);

    /* 默认配置往返。 */
    np_layout_cfg_init(&c);
    CHECK(np_layout_cfg_save(&c, buf, sizeof buf));
    CHECK(strcmp(buf, "900|1400|175|260|0") == 0);
    CHECK(np_layout_cfg_load(&r, buf) && r.compact_th == 900);
    CHECK(!np_layout_cfg_save(&c, buf, 4));      /* 截断拒绝 */
    CHECK(buf[0] == '\0');
    CHECK(!np_layout_cfg_save(NULL, buf, sizeof buf));

    /* 损坏输入整体拒绝：r 保持原值。 */
    memset(&r, 0x5A, sizeof r);
    {
        np_layout_cfg_t keep = r;
        const char *bad[] = {
            "", "900|1400|175|260", "900|1400|175|260|0|1",
            "900|1400|175|260|2", "900|900|175|260|0",
            "0|1400|175|260|0", "900|1400|1001|260|0",
            "900|1400|175|2001|0", "-1|1400|175|260|0",
            "abc|1400|175|260|0", "900|1400|175|260|-1",
            "900|1400|175|260|x", "900|1400|175|260|0;",
            "900|1400|175|260|99999999999999999999",
            "900||175|260|0", "900|1400|175|260|0\n"
        };
        size_t i;
        for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
            CHECK(!np_layout_cfg_load(&r, bad[i]));
            CHECK(memcmp(&r, &keep, sizeof r) == 0);
        }
        CHECK(!np_layout_cfg_load(&r, NULL));
        CHECK(!np_layout_cfg_load(NULL, buf));
    }
}

int main(void)
{
    test_cfg_init();
    test_breakpoints();
    test_priority();
    test_rank_cap();
    test_sidebar();
    test_reject();
    test_clamp();
    test_render();
    test_cfg_io();
    printf("test_layout: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
