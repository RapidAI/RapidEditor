/* test_dc7_symbols.c — DC7 符号与调试信息融合单元测试 */
#include "np_dc7.h"
#include "np_binsummary.h"
#include "np_decomp.h"
#include "np_dc2.h"
#include "np_dc3.h"
#include <stdio.h>
#include <string.h>

static int g_checks = 0, g_fails = 0;
#define CHECK(c) do { g_checks++; if (!(c)) { \
    printf("FAIL L%d: %s\n", __LINE__, #c); g_fails++; } } while (0)

/* 大结构一律 static：np_dc7_result_t ~1.5MB，MSVC 默认 1MB 栈会静默崩溃 */
static np_bs_result_t g_bs;
static np_dc_result_t g_dc;
static np_dc2_result_t g_dc2;
static np_dc3_result_t g_dc3;
static np_dc7_result_t g_r;
static np_dc7_result_t g_r2;

static void make_bs(void)
{
    memset(&g_bs, 0, sizeof g_bs);
    g_bs.nsymbols = 2;
    snprintf(g_bs.symbols[0].name, sizeof g_bs.symbols[0].name, "%s", "main_func");
    g_bs.symbols[0].value = 0x1000;
    g_bs.symbols[0].bind = NP_BS_SYM_GLOBAL;
    g_bs.symbols[0].undefined = false;
    g_bs.symbols[0].is_func = true;
    snprintf(g_bs.symbols[0].ref, sizeof g_bs.symbols[0].ref, "%s", "sample.bin:0x0100");
    snprintf(g_bs.symbols[1].name, sizeof g_bs.symbols[1].name, "%s", "g_counter");
    g_bs.symbols[1].value = 0x2000;
    g_bs.symbols[1].bind = NP_BS_SYM_GLOBAL;
    g_bs.symbols[1].is_func = false;
    g_bs.nimports = 1;
    snprintf(g_bs.imports[0].name, sizeof g_bs.imports[0].name, "%s", "printf");
    snprintf(g_bs.imports[0].lib, sizeof g_bs.imports[0].lib, "%s", "msvcrt.dll");
}

static void make_ai(void)
{
    memset(&g_dc, 0, sizeof g_dc);
    snprintf(g_dc.func_name, sizeof g_dc.func_name, "%s", "ai_main_guess");
    g_dc.func_addr = 0x1000;
    g_dc.conf = 50;
    g_dc.candidate = true;

    memset(&g_dc2, 0, sizeof g_dc2);
    snprintf(g_dc2.func_name, sizeof g_dc2.func_name, "%s", "generatedMain");
    g_dc2.func_addr = 0x1000;
    g_dc2.conf = 55;
    g_dc2.from_ai = true;
    g_dc2.candidate = true;

    memset(&g_dc3, 0, sizeof g_dc3);
    snprintf(g_dc3.func_name, sizeof g_dc3.func_name, "%s", "dc3_main");
    g_dc3.func_addr = 0x1000;
}

static bool ai_name_backend(const char *ctx, char *out, size_t cap, void *user)
{
    (void)user;
    if (!ctx || strstr(ctx, "main_func") == NULL) return false;
    snprintf(out, cap, "%s", "0x3000 ai_helper func ai\n0x1000 ai_alias_guess func ai");
    return true;
}

static bool ai_name_fail(const char *ctx, char *out, size_t cap, void *user)
{
    (void)ctx; (void)out; (void)cap; (void)user;
    return false;
}

static void test_status_source_names(void)
{
    CHECK(strcmp(np_dc7_status_name(NP_DC7_OK), "OK") == 0);
    CHECK(strcmp(np_dc7_status_name(NP_DC7_ERR_ARG), "ERR_ARG") == 0);
    CHECK(strcmp(np_dc7_status_name(NP_DC7_ERR_FULL), "ERR_FULL") == 0);
    CHECK(strcmp(np_dc7_status_name(NP_DC7_ERR_NOEVIDENCE), "ERR_NOEVIDENCE") == 0);
    CHECK(strcmp(np_dc7_source_name(NP_DC7_SRC_SYMBOL), "symtab 符号") == 0);
    CHECK(strcmp(np_dc7_source_name(NP_DC7_SRC_DWARF), "DWARF 调试名") == 0);
    CHECK(strcmp(np_dc7_source_name(NP_DC7_SRC_PDB), "PDB 调试名") == 0);
    CHECK(strcmp(np_dc7_source_name(NP_DC7_SRC_AI_DC1), "AI·DC1 伪代码") == 0);
    CHECK(np_dc7_source_is_strong(NP_DC7_SRC_SYMBOL) == true);
    CHECK(np_dc7_source_is_strong(NP_DC7_SRC_PDB) == true);
    CHECK(np_dc7_source_is_strong(NP_DC7_SRC_AI_DC1) == false);
    CHECK(np_dc7_source_is_strong(NP_DC7_SRC_NONE) == false);
}

static void test_symbol_only(void)
{
    make_bs();
    CHECK(np_dc7_fuse(&g_bs, NULL, NULL, NULL, NULL, NULL, NULL, "sym.bin", &g_r) == NP_DC7_OK);
    /* main_func@0x1000, g_counter@0x2000, printf@0x0 = 3 条目 */
    CHECK(g_r.nentries == 3);
    CHECK(g_r.nconflicts == 0);
    CHECK(g_r.nimported == 0);
    CHECK(g_r.ai_used == false);
    {
        const np_dc7_entry_t *e = np_dc7_entry_for_addr(&g_r, 0x1000);
        CHECK(e != NULL);
        CHECK(strcmp(e->chosen_name, "main_func") == 0);
        CHECK(e->chosen_source == NP_DC7_SRC_SYMBOL);
        CHECK(e->chosen_conf >= 85);
        CHECK(e->conflict == false);
        CHECK(e->nevidence == 1);
        CHECK(e->ev[0].candidate == false);
    }
    CHECK(np_dc7_entry_for_addr(&g_r, 0x9999) == NULL);
    CHECK(np_dc7_entry_for_name(&g_r, "g_counter") != NULL);
    CHECK(np_dc7_entry_for_name(&g_r, "no_such") == NULL);
}

static void test_l1_wins_over_ai(void)
{
    make_bs();
    make_ai();
    CHECK(np_dc7_fuse(&g_bs, NULL, &g_dc, &g_dc2, &g_dc3,
                      NULL, NULL, "clash.bin", &g_r) == NP_DC7_OK);
    {
        const np_dc7_entry_t *e = np_dc7_entry_for_addr(&g_r, 0x1000);
        int i, n_ai = 0;
        CHECK(e != NULL);
        /* 关键：AI 名字再多，L1 已有符号恒胜出 */
        CHECK(strcmp(e->chosen_name, "main_func") == 0);
        CHECK(e->chosen_source == NP_DC7_SRC_SYMBOL);
        CHECK(e->conflict == true);
        CHECK(e->nevidence == 4);  /* 1 L1 + 3 L2 */
        for (i = 0; i < e->nevidence; i++) {
            if (np_dc7_source_is_strong(e->ev[i].source)) {
                CHECK(e->ev[i].candidate == false);
                CHECK(e->ev[i].conf >= 85);
            } else {
                n_ai++;
                CHECK(e->ev[i].candidate == true);
                CHECK(e->ev[i].conf <= 60);
            }
        }
        CHECK(n_ai == 3);
        CHECK(g_r.nconflicts >= 1);
    }
    /* AI 名字仍可通过别名查到条目（并列保留，不覆盖） */
    CHECK(np_dc7_entry_for_name(&g_r, "ai_main_guess") != NULL);
    CHECK(np_dc7_entry_for_name(&g_r, "generatedMain") != NULL);
    CHECK(np_dc7_entry_for_name(&g_r, "dc3_main") != NULL);
}

static void test_debug_text_parse(void)
{
    const char *dbg =
        "0x1000 main_func func dwarf\n"     /* 与符号同名 → 不冲突，D更高 */
        "0x4000 only_dbg func dwarf\n"
        "0x5000 pdb_name func pdb\n"
        "0x6000 external_name var external\n"
        "garbage line ignored\n"
        "# comment ignored\n"
        "\n"
        "0x7000 no_explicit_kind\n";
    make_bs();
    CHECK(np_dc7_fuse(&g_bs, dbg, NULL, NULL, NULL, NULL, NULL, "dbg.bin", &g_r) == NP_DC7_OK);
    CHECK(g_r.nimported == 5);  /* 5 条有效行 */
    CHECK(g_r.nskipped == 1);   /* garbage 行；注释与空行有意跳过不计 */
    {
        const np_dc7_entry_t *e = np_dc7_entry_for_addr(&g_r, 0x4000);
        CHECK(e != NULL);
        CHECK(strcmp(e->chosen_name, "only_dbg") == 0);
        CHECK(e->chosen_source == NP_DC7_SRC_DWARF);
        CHECK(e->chosen_conf >= 85);
    }
    {
        const np_dc7_entry_t *e = np_dc7_entry_for_addr(&g_r, 0x5000);
        CHECK(e != NULL);
        CHECK(e->chosen_source == NP_DC7_SRC_PDB);
    }
    /* 空行/注释未产生条目 */
    CHECK(np_dc7_entry_for_addr(&g_r, 0x9999) == NULL);
}

static void test_l1_rank(void)
{
    /* 同一地址：symtab + DWARF + PDB 三者名字不同，PDB 应胜出 */
    const char *dbg =
        "0x1000 dwarf_name func dwarf\n"
        "0x1000 pdb_name func pdb\n";
    make_bs();  /* main_func@symtab 0x1000 */
    CHECK(np_dc7_fuse(&g_bs, dbg, NULL, NULL, NULL, NULL, NULL, "rank.bin", &g_r) == NP_DC7_OK);
    {
        const np_dc7_entry_t *e = np_dc7_entry_for_addr(&g_r, 0x1000);
        CHECK(e != NULL);
        CHECK(strcmp(e->chosen_name, "pdb_name") == 0);  /* PDB > DWARF > symtab */
        CHECK(e->chosen_source == NP_DC7_SRC_PDB);
        CHECK(e->conflict == true);
        CHECK(e->nevidence == 3);
    }
}

static void test_ai_callback(void)
{
    make_bs();
    make_ai();
    CHECK(np_dc7_fuse(&g_bs, NULL, &g_dc, NULL, NULL,
                      ai_name_backend, NULL, "aibk.bin", &g_r) == NP_DC7_OK);
    CHECK(g_r.ai_used == true);
    {
        const np_dc7_entry_t *e = np_dc7_entry_for_addr(&g_r, 0x3000);
        CHECK(e != NULL);
        CHECK(strcmp(e->chosen_name, "ai_helper") == 0);
        CHECK(e->chosen_source == NP_DC7_SRC_AI_CUSTOM);
        CHECK(e->ev[0].candidate == true);
    }
    /* 回填 0x1000 的 AI 名不得覆盖 L1 的 main_func */
    {
        const np_dc7_entry_t *e = np_dc7_entry_for_addr(&g_r, 0x1000);
        CHECK(e != NULL);
        CHECK(strcmp(e->chosen_name, "main_func") == 0);
        CHECK(np_dc7_entry_for_name(&g_r, "ai_alias_guess") != NULL);
    }
}

static void test_ai_fail_closed(void)
{
    make_bs();
    CHECK(np_dc7_fuse(&g_bs, NULL, NULL, NULL, NULL,
                      ai_name_fail, NULL, "fail.bin", &g_r) == NP_DC7_OK);
    CHECK(g_r.ai_used == false);       /* 回调失败不标记参与 */
    CHECK(g_r.nconflicts == 0);
    {
        const np_dc7_entry_t *e = np_dc7_entry_for_addr(&g_r, 0x1000);
        CHECK(e != NULL && strcmp(e->chosen_name, "main_func") == 0);
    }
}

static void test_apply_ai_names(void)
{
    make_bs();
    CHECK(np_dc7_fuse(&g_bs, NULL, NULL, NULL, NULL, NULL, NULL, "apply.bin", &g_r) == NP_DC7_OK);
    /* 即便回填文本伪称 dwarf，也不得提权为 L1 */
    CHECK(np_dc7_apply_ai_names(&g_r, "0x1000 fake_dwarf func dwarf\n0x7000 new_alias func ai\n") == 2);
    CHECK(g_r.ai_used == true);
    {
        const np_dc7_entry_t *e = np_dc7_entry_for_addr(&g_r, 0x1000);
        CHECK(e != NULL);
        CHECK(strcmp(e->chosen_name, "main_func") == 0);  /* L1 未被覆盖 */
        CHECK(np_dc7_entry_for_name(&g_r, "fake_dwarf") != NULL);  /* 别名保留 */
        {
            int i;
            for (i = 0; i < e->nevidence; i++) {
                if (strcmp(e->ev[i].name, "fake_dwarf") == 0) {
                    CHECK(e->ev[i].source == NP_DC7_SRC_AI_CUSTOM);
                    CHECK(e->ev[i].conf == 45);
                    CHECK(e->ev[i].candidate == true);
                }
            }
        }
    }
    CHECK(np_dc7_apply_ai_names(&g_r, NULL) == -1);
    CHECK(np_dc7_apply_ai_names(NULL, "x") == -1);
}

static void test_context_and_render(void)
{
    char ctx[NP_DC7_MAX_CTX];
    char md[NP_DC7_MAX_RENDER];
    int n;
    make_bs();
    make_ai();
    CHECK(np_dc7_fuse(&g_bs, "0x1000 main_func func dwarf\n", &g_dc, &g_dc2, &g_dc3,
                      NULL, NULL, "render.bin", &g_r) == NP_DC7_OK);
    CHECK(np_dc7_build_context(&g_r, ctx, sizeof ctx) > 0);
    CHECK(strstr(ctx, "强证据优先") != NULL);
    CHECK(strstr(ctx, "main_func") != NULL);
    CHECK(strstr(ctx, "命名冲突") != NULL);
    CHECK(np_dc7_build_context(&g_r, NULL, sizeof ctx) == -1);
    CHECK(np_dc7_build_context(NULL, ctx, sizeof ctx) == -1);

    n = np_dc7_render(&g_r, md, sizeof md);
    CHECK(n > 0);
    CHECK(strstr(md, "DC7 符号与调试信息融合") != NULL);
    CHECK(strstr(md, "来源 / 置信度并列") != NULL);
    CHECK(strstr(md, "AI 命名仅作候选别名") != NULL);
    CHECK(strstr(md, "命名冲突") != NULL);
    CHECK(strstr(md, "main_func") != NULL);
    CHECK(strstr(md, "L1 工具结论") != NULL);
    CHECK(strstr(md, "候选·待确认") != NULL);
    CHECK(np_dc7_render(&g_r, NULL, sizeof md) == -1);
    CHECK(np_dc7_render(NULL, md, sizeof md) == -1);
}

static void test_arg_errors(void)
{
    memset(&g_bs, 0, sizeof g_bs);
    CHECK(np_dc7_fuse(NULL, NULL, NULL, NULL, NULL, NULL, NULL, "x", NULL) == NP_DC7_ERR_ARG);
    CHECK(np_dc7_fuse(NULL, NULL, NULL, NULL, NULL, NULL, NULL, "x", &g_r2) == NP_DC7_ERR_NOEVIDENCE);
    CHECK(np_dc7_entry_for_addr(NULL, 0x1000) == NULL);
    CHECK(np_dc7_entry_for_name(&g_r2, "x") == NULL);
}

int main(void)
{
    test_status_source_names();
    test_symbol_only();
    test_l1_wins_over_ai();
    test_debug_text_parse();
    test_l1_rank();
    test_ai_callback();
    test_ai_fail_closed();
    test_apply_ai_names();
    test_context_and_render();
    test_arg_errors();
    printf("DC7 tests: %d checks, %d failures\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
