/* test_dc6_module.c — DC6 模块级重构与依赖图单元测试 */
#include "np_dc6.h"
#include "np_cfg.h"
#include "np_binsummary.h"
#include <stdio.h>
#include <string.h>

static int g_checks = 0, g_fails = 0;
#define CHECK(c) do { g_checks++; if (!(c)) { \
    printf("FAIL L%d: %s\n", __LINE__, #c); g_fails++; } } while (0)

/* 构造一个含 4 函数的 CFG：f1->f2->f3 调用链（连通），f4 独立；
 * blocks[0..3] 分别属 f1..f4，edges 用 CALL 边连接。 */
static void make_cfg(np_cfg_graph_t *g)
{
    memset(g, 0, sizeof(*g));
    g->nfuncs = 4;
    g->ninstructions = 40;
    /* f1 */
    snprintf(g->funcs[0].name, sizeof g->funcs[0].name, "%s", "pkg_parse_header");
    g->funcs[0].start_insn = 0;  g->funcs[0].end_insn = 9;
    g->funcs[0].start_addr = 0x1000; g->funcs[0].end_addr = 0x1040;
    g->funcs[0].conf = 80; g->funcs[0].nblocks = 1;
    /* f2 */
    snprintf(g->funcs[1].name, sizeof g->funcs[1].name, "%s", "pkg_parse_body");
    g->funcs[1].start_insn = 10; g->funcs[1].end_insn = 19;
    g->funcs[1].start_addr = 0x1050; g->funcs[1].end_addr = 0x1090;
    g->funcs[1].conf = 72; g->funcs[1].nblocks = 1;
    /* f3 */
    snprintf(g->funcs[2].name, sizeof g->funcs[2].name, "%s", "pkg_checksum");
    g->funcs[2].start_insn = 20; g->funcs[2].end_insn = 29;
    g->funcs[2].start_addr = 0x10A0; g->funcs[2].end_addr = 0x10E0;
    g->funcs[2].conf = 68; g->funcs[2].nblocks = 1;
    /* f4（独立） */
    snprintf(g->funcs[3].name, sizeof g->funcs[3].name, "%s", "util_log");
    g->funcs[3].start_insn = 30; g->funcs[3].end_insn = 39;
    g->funcs[3].start_addr = 0x2000; g->funcs[3].end_addr = 0x2030;
    g->funcs[3].conf = 60; g->funcs[3].nblocks = 1;

    g->nblocks = 4;
    g->blocks[0].id = 0; g->blocks[0].start_insn = 0;  g->blocks[0].func_index = 0;
    g->blocks[1].id = 1; g->blocks[1].start_insn = 10; g->blocks[1].func_index = 1;
    g->blocks[2].id = 2; g->blocks[2].start_insn = 20; g->blocks[2].func_index = 2;
    g->blocks[3].id = 3; g->blocks[3].start_insn = 30; g->blocks[3].func_index = 3;

    /* f1(blk0) -> f2(0x1050)；f2(blk1) -> f3(0x10A0) */
    g->nedges = 2;
    g->edges[0].from = 0; g->edges[0].to = 1;
    g->edges[0].kind = NP_CFG_E_CALL;
    g->edges[0].target_addr = 0x1050; g->edges[0].target_insn = 10;
    g->edges[1].from = 1; g->edges[1].to = 2;
    g->edges[1].kind = NP_CFG_E_CALL;
    g->edges[1].target_addr = 0x10A0; g->edges[1].target_insn = 20;
}

static void make_bs(np_bs_result_t *bs)
{
    memset(bs, 0, sizeof(*bs));
    bs->nsymbols = 3;
    /* 导入符号 */
    snprintf(bs->symbols[0].name, sizeof bs->symbols[0].name, "%s", "memcpy");
    bs->symbols[0].undefined = true;
    bs->symbols[0].is_func = true;
    bs->symbols[0].bind = NP_BS_SYM_GLOBAL;
    snprintf(bs->symbols[0].ref, sizeof bs->symbols[0].ref, "%s", "sample.bin:0x0000");
    /* 全局数据符号 */
    snprintf(bs->symbols[1].name, sizeof bs->symbols[1].name, "%s", "g_counter");
    bs->symbols[1].undefined = false;
    bs->symbols[1].is_func = false;
    bs->symbols[1].bind = NP_BS_SYM_GLOBAL;
    bs->symbols[1].value = 0x4000;
    snprintf(bs->symbols[1].ref, sizeof bs->symbols[1].ref, "%s", "sample.bin:0x0100");
    /* 局部函数符号（不应纳入摘要） */
    snprintf(bs->symbols[2].name, sizeof bs->symbols[2].name, "%s", "local_helper");
    bs->symbols[2].undefined = false;
    bs->symbols[2].is_func = true;
    bs->symbols[2].bind = NP_BS_SYM_LOCAL;
}

static bool ai_backend(const char *ctx, char *out, size_t cap, void *user)
{
    (void)user;
    if (!ctx || strstr(ctx, "pkg_parse_header") == NULL) return false;
    snprintf(out, cap, "%s", "解析并校验数据包格式的模块");
    return true;
}

static bool ai_backend_fail(const char *ctx, char *out, size_t cap, void *user)
{
    (void)ctx; (void)out; (void)cap; (void)user;
    return false;
}

static void test_status_names(void)
{
    CHECK(strcmp(np_dc6_status_name(NP_DC6_OK), "OK") == 0);
    CHECK(strcmp(np_dc6_status_name(NP_DC6_ERR_ARG), "ERR_ARG") == 0);
    CHECK(strcmp(np_dc6_status_name(NP_DC6_ERR_FULL), "ERR_FULL") == 0);
    CHECK(strcmp(np_dc6_status_name(NP_DC6_ERR_NOFUNC), "ERR_NOFUNC") == 0);
    CHECK(strcmp(np_dc6_cluster_name(NP_DC6_CLUSTER_CALLGRAPH), "CALL 图连通分量") == 0);
    CHECK(strcmp(np_dc6_cluster_name(NP_DC6_CLUSTER_ADDR_RANGE), "地址邻近(降级)") == 0);
}

static void test_callgraph_cluster(void)
{
    static np_cfg_graph_t g;
    static np_dc6_result_t r;
    make_cfg(&g);
    CHECK(np_dc6_analyze(&g, NULL, NULL, 0, NULL, NULL, "sample.bin", &r) == NP_DC6_OK);
    /* f1-f2-f3 连通为一模块，f4 独立 → 共 2 模块 */
    CHECK(r.nmodules == 2);
    CHECK(r.modules[0].cluster == NP_DC6_CLUSTER_CALLGRAPH);
    CHECK(r.modules[0].nmembers == 3);
    CHECK(r.modules[0].candidate == true);
    CHECK(strstr(r.modules[0].name, "pkg") != NULL);
    /* 连通分量模块置信度上限 75 */
    CHECK(r.modules[0].conf >= 35 && r.modules[0].conf <= 75);
    /* f4 独立模块，无 CALL 边 */
    CHECK(r.modules[1].nmembers == 1);
    CHECK(r.modules[1].nedges == 0);
    CHECK(r.ai_used == false);
    CHECK(strstr(r.note, "L3") != NULL);
    CHECK(strstr(r.algorithm, "CALL") != NULL);
}

static void test_addr_range_fallback(void)
{
    static np_cfg_graph_t g;
    static np_dc6_result_t r;
    int i;
    make_cfg(&g);
    /* 抹掉所有 CALL 边，触发地址邻近降级 */
    g.nedges = 0;
    CHECK(np_dc6_analyze(&g, NULL, NULL, 0, NULL, NULL, "fallback.bin", &r) == NP_DC6_OK);
    CHECK(r.nmodules >= 1);
    CHECK(r.modules[0].cluster == NP_DC6_CLUSTER_ADDR_RANGE);
    /* 地址邻近置信度上限 40，且带降级缺口 */
    CHECK(r.modules[0].conf <= 40);
    {
        bool has_gap = false;
        for (i = 0; i < r.modules[0].ngaps; i++)
            if (strstr(r.modules[0].gaps[i], "地址邻近") ||
                strstr(r.modules[0].gaps[i], "CALL")) has_gap = true;
        CHECK(has_gap);
    }
}

static void test_symbols(void)
{
    static np_cfg_graph_t g;
    static np_bs_result_t bs;
    static np_dc6_result_t r;
    int i, found_import = 0, found_global = 0;
    make_cfg(&g);
    make_bs(&bs);
    CHECK(np_dc6_analyze(&g, &bs, NULL, 0, NULL, NULL, "sym.bin", &r) == NP_DC6_OK);
    /* 全局/导入符号挂在第一个模块 */
    CHECK(r.modules[0].nsymbols == 2);
    for (i = 0; i < r.modules[0].nsymbols; i++) {
        const np_dc6_symbol_t *s = &r.modules[0].symbols[i];
        if (strcmp(s->kind, "import") == 0 && strcmp(s->name, "memcpy") == 0) found_import = 1;
        if (strcmp(s->kind, "global") == 0 && strcmp(s->name, "g_counter") == 0) found_global = 1;
    }
    CHECK(found_import == 1);
    CHECK(found_global == 1);
}

static void test_callgraph_edges(void)
{
    static np_cfg_graph_t g;
    static np_dc6_result_t r;
    int i, internal = 0, cross = 0;
    make_cfg(&g);
    CHECK(np_dc6_analyze(&g, NULL, NULL, 0, NULL, NULL, "edges.bin", &r) == NP_DC6_OK);
    /* 连通模块有 2 条内部 CALL 边，锚点回跳到 insn 0/10 */
    CHECK(r.modules[0].nedges == 2);
    for (i = 0; i < r.modules[0].nedges; i++) {
        const np_dc6_edge_t *e = &r.modules[0].edges[i];
        if (e->cross_module) cross++; else internal++;
        CHECK(e->from_insn != SIZE_MAX);
    }
    CHECK(internal == 2);
    CHECK(cross == 0);
}

static void test_ai_callback(void)
{
    static np_cfg_graph_t g;
    static np_dc6_result_t r;
    make_cfg(&g);
    CHECK(np_dc6_analyze(&g, NULL, NULL, 0, ai_backend, NULL, "ai.bin", &r) == NP_DC6_OK);
    CHECK(r.ai_used == true);
    /* 第一个模块（pkg_*）命中 AI 摘要；第二个模块 fail-closed 保留内置摘要 */
    CHECK(r.modules[0].from_ai == true);
    CHECK(strstr(r.modules[0].purpose, "AI 候选用途") != NULL);
    CHECK(strstr(r.modules[0].purpose, "解析并校验数据包") != NULL);
    CHECK(r.modules[1].from_ai == false);
    CHECK(strstr(r.modules[1].purpose, "整体用途未确认") != NULL);
    CHECK(strstr(r.algorithm, "AI") != NULL);
}

static void test_ai_fail_closed(void)
{
    static np_cfg_graph_t g;
    static np_dc6_result_t r;
    make_cfg(&g);
    CHECK(np_dc6_analyze(&g, NULL, NULL, 0, ai_backend_fail, NULL, "fail.bin", &r) == NP_DC6_OK);
    CHECK(r.ai_used == true);          /* 回调存在即标记参与 */
    CHECK(r.modules[0].from_ai == false); /* 但失败时保留保守摘要 */
    CHECK(strstr(r.modules[0].purpose, "整体用途未确认") != NULL);
}

static void test_apply_summary(void)
{
    static np_cfg_graph_t g;
    static np_dc6_result_t r;
    make_cfg(&g);
    CHECK(np_dc6_analyze(&g, NULL, NULL, 0, NULL, NULL, "apply.bin", &r) == NP_DC6_OK);
    CHECK(np_dc6_apply_summary(&r, 0, "  管理\n缓冲区与解析\t ") == NP_DC6_OK);
    CHECK(r.modules[0].from_ai == true);
    CHECK(r.ai_used == true);
    CHECK(strstr(r.modules[0].purpose, "管理 缓冲区与解析") != NULL);
    CHECK(strstr(r.modules[0].purpose, "\n") == NULL); /* 换行被压缩 */
    /* 清洗后为空 → 拒绝 */
    CHECK(np_dc6_apply_summary(&r, 0, "  \n\t ") == NP_DC6_ERR_ARG);
    CHECK(np_dc6_apply_summary(&r, -1, "x") == NP_DC6_ERR_ARG);
    CHECK(np_dc6_apply_summary(&r, r.nmodules, "x") == NP_DC6_ERR_ARG);
}

static void test_find_member(void)
{
    static np_cfg_graph_t g;
    static np_dc6_result_t r;
    size_t insn = SIZE_MAX;
    uint64_t addr = 0;
    make_cfg(&g);
    CHECK(np_dc6_analyze(&g, NULL, NULL, 0, NULL, NULL, "find.bin", &r) == NP_DC6_OK);
    CHECK(np_dc6_find_member(&r, "pkg_checksum", &insn, &addr) == true);
    CHECK(insn == 20);
    CHECK(addr == 0x10A0);
    CHECK(np_dc6_find_member(&r, "util_log", NULL, NULL) == true);
    CHECK(np_dc6_find_member(&r, "no_such_func", NULL, NULL) == false);
    CHECK(np_dc6_find_member(NULL, "x", NULL, NULL) == false);
}

static void test_context(void)
{
    static np_cfg_graph_t g;
    static np_bs_result_t bs;
    static np_dc6_result_t r;
    char ctx[NP_DC6_MAX_CTX];
    make_cfg(&g);
    make_bs(&bs);
    CHECK(np_dc6_analyze(&g, &bs, NULL, 0, NULL, NULL, "ctx.bin", &r) == NP_DC6_OK);
    CHECK(np_dc6_build_module_context(&r, 0, ctx, sizeof ctx) > 0);
    CHECK(strstr(ctx, "L3") != NULL);
    CHECK(strstr(ctx, "pkg_parse_header") != NULL);
    CHECK(strstr(ctx, "回跳锚点") != NULL);
    CHECK(strstr(ctx, "memcpy") != NULL);
    CHECK(strstr(ctx, "调用边") != NULL);
    CHECK(np_dc6_build_module_context(&r, -1, ctx, sizeof ctx) == -1);
    CHECK(np_dc6_build_module_context(&r, r.nmodules, ctx, sizeof ctx) == -1);
    CHECK(np_dc6_build_module_context(&r, 0, NULL, sizeof ctx) == -1);
}

static void test_render(void)
{
    static np_cfg_graph_t g;
    static np_bs_result_t bs;
    static np_dc6_result_t r;
    char md[NP_DC6_MAX_RENDER];
    int n;
    make_cfg(&g);
    make_bs(&bs);
    CHECK(np_dc6_analyze(&g, &bs, NULL, 0, ai_backend, NULL, "render.bin", &r) == NP_DC6_OK);
    n = np_dc6_render(&r, md, sizeof md);
    CHECK(n > 0);
    CHECK(strstr(md, "DC6 模块级重构") != NULL);
    CHECK(strstr(md, "L3 模块假设") != NULL);
    CHECK(strstr(md, "聚类算法") != NULL);
    CHECK(strstr(md, "调用图") != NULL);
    CHECK(strstr(md, "已知缺口") != NULL);
    CHECK(strstr(md, "回跳") != NULL);
    CHECK(strstr(md, "pkg_parse_header") != NULL);
    CHECK(np_dc6_render(&r, NULL, sizeof md) == -1);
    CHECK(np_dc6_render(NULL, md, sizeof md) == -1);
}

static void test_arg_errors(void)
{
    static np_cfg_graph_t g;
    static np_dc6_result_t r;
    memset(&g, 0, sizeof g);
    CHECK(np_dc6_analyze(NULL, NULL, NULL, 0, NULL, NULL, "x", &r) == NP_DC6_ERR_ARG);
    CHECK(np_dc6_analyze(&g, NULL, NULL, 0, NULL, NULL, "x", &r) == NP_DC6_ERR_NOFUNC);
    CHECK(np_dc6_analyze(&g, NULL, NULL, 0, NULL, NULL, "x", NULL) == NP_DC6_ERR_ARG);
    make_cfg(&g);
    g.nfuncs = 0;
    CHECK(np_dc6_analyze(&g, NULL, NULL, 0, NULL, NULL, "x", &r) == NP_DC6_ERR_NOFUNC);
}

int main(void)
{
    test_status_names();
    test_callgraph_cluster();
    test_addr_range_fallback();
    test_symbols();
    test_callgraph_edges();
    test_ai_callback();
    test_ai_fail_closed();
    test_apply_summary();
    test_find_member();
    test_context();
    test_render();
    test_arg_errors();
    printf("DC6 tests: %d checks, %d failures\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
