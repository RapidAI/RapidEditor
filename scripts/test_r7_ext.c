/* test_r7_ext.c — R7 深度分析器扩展单元测试（C99 / 无 UI）. */
#include "np_r7ext.h"
#include <stdio.h>
#include <string.h>

static int checks = 0, failures = 0;
#define CHECK(c) do { checks++; if (!(c)) { \
    printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

/* 结果结构约 120KB，MSVC 默认 1MB 栈，必须 static */
static np_r7_registry_t g_reg;
static np_r7_result_t   g_r;
static char g_buf[NP_R7_MAX_RENDER];

static void test_status_names(void)
{
    CHECK(strcmp(np_r7_status_name(NP_R7_OK), "OK") == 0);
    CHECK(strcmp(np_r7_status_name(NP_R7_ERR_ARG), "ERR_ARG") == 0);
    CHECK(strcmp(np_r7_status_name(NP_R7_ERR_FULL), "ERR_FULL") == 0);
    CHECK(strcmp(np_r7_status_name(NP_R7_ERR_NOBACKEND), "ERR_NOBACKEND") == 0);
    CHECK(strcmp(np_r7_status_name(NP_R7_ERR_NOMATCH), "ERR_NOMATCH") == 0);
    CHECK(strcmp(np_r7_status_name((np_r7_status_t)99), "?") == 0);
}

static void test_cap_names(void)
{
    CHECK(strcmp(np_r7_cap_name(NP_R7_CAP_PSEUDOCODE), "pseudocode") == 0);
    CHECK(strcmp(np_r7_cap_name(NP_R7_CAP_SYMBOLS), "symbols") == 0);
    CHECK(strcmp(np_r7_cap_name(NP_R7_CAP_IMPORTS), "imports") == 0);
    CHECK(strcmp(np_r7_cap_name(NP_R7_CAP_DEBUG), "debug") == 0);
    CHECK(strcmp(np_r7_cap_name(NP_R7_CAP_OFFSETMAP), "offsetmap") == 0);
    CHECK(strcmp(np_r7_cap_name(NP_R7_CAP_ARCH_LOONG), "loongarch") == 0);
    CHECK(strcmp(np_r7_cap_name(NP_R7_CAP_LOCALONLY), "local-only") == 0);
    CHECK(strcmp(np_r7_cap_name(0x80000000u), "?") == 0);
}

static void test_caps_text(void)
{
    CHECK(np_r7_caps_text(0, g_buf, sizeof g_buf) > 0);
    CHECK(strcmp(g_buf, "(none)") == 0);
    CHECK(np_r7_caps_text(NP_R7_CAP_PSEUDOCODE | NP_R7_CAP_OFFSETMAP, g_buf, sizeof g_buf) > 0);
    CHECK(strstr(g_buf, "pseudocode") != NULL);
    CHECK(strstr(g_buf, "offsetmap") != NULL);
    CHECK(np_r7_caps_text(0, NULL, 0) == -1);
}

static void test_register(void)
{
    np_r7_registry_init(&g_reg);
    CHECK(g_reg.n == 0);
    CHECK(np_r7_register(&g_reg, "Ghidra-headless", NP_DC_GHIDRA,
                         NP_R7_CAP_PSEUDOCODE | NP_R7_CAP_SYMBOLS |
                         NP_R7_CAP_OFFSETMAP | NP_R7_CAP_LOCALONLY,
                         "11.2", 85, "需 JDK") == NP_R7_OK);
    CHECK(np_r7_register(&g_reg, "rizin", NP_DC_RIZIN,
                         NP_R7_CAP_PSEUDOCODE | NP_R7_CAP_SYMBOLS |
                         NP_R7_CAP_OFFSETMAP | NP_R7_CAP_LOCALONLY,
                         "0.7", 75, "本地") == NP_R7_OK);
    CHECK(np_r7_register(&g_reg, "retdec", NP_DC_RETDEC,
                         NP_R7_CAP_PSEUDOCODE | NP_R7_CAP_SYMBOLS,
                         "", 60, "可能需服务") == NP_R7_OK);
    CHECK(g_reg.n == 3);
    /* 去重更新：同名覆盖 */
    CHECK(np_r7_register(&g_reg, "rizin", NP_DC_RIZIN,
                         NP_R7_CAP_PSEUDOCODE | NP_R7_CAP_SYMBOLS |
                         NP_R7_CAP_OFFSETMAP | NP_R7_CAP_LOCALONLY |
                         NP_R7_CAP_ARCH_LOONG,
                         "0.7.4", 78, "v6") == NP_R7_OK);
    CHECK(g_reg.n == 3);
    CHECK(strcmp(g_reg.items[1].version, "0.7.4") == 0);
    CHECK(g_reg.items[1].conf == 78);
    CHECK((g_reg.items[1].caps & NP_R7_CAP_ARCH_LOONG) != 0);
    /* 参数错误 */
    CHECK(np_r7_register(NULL, "x", NP_DC_CUSTOM, 0, NULL, 0, NULL) == NP_R7_ERR_ARG);
    CHECK(np_r7_register(&g_reg, "", NP_DC_CUSTOM, 0, NULL, 0, NULL) == NP_R7_ERR_ARG);
    /* 置信度钳制 */
    CHECK(np_r7_register(&g_reg, "钳制上", NP_DC_CUSTOM, 0, NULL, 999, NULL) == NP_R7_OK);
    CHECK(g_reg.items[3].conf == 100);
    CHECK(np_r7_register(&g_reg, "钳制下", NP_DC_CUSTOM, 0, NULL, -5, NULL) == NP_R7_OK);
    CHECK(g_reg.items[4].conf == 0);
    /* 容量上限 */
    {
        int i;
        for (i = g_reg.n; i < NP_R7_MAX_BACKENDS; i++) {
            snprintf(g_buf, sizeof g_buf, "b%d", i);
            (void)np_r7_register(&g_reg, g_buf, NP_DC_CUSTOM, 0, NULL, 50, NULL);
        }
        CHECK(g_reg.n == NP_R7_MAX_BACKENDS);
        CHECK(np_r7_register(&g_reg, "overflow", NP_DC_CUSTOM, 0, NULL, 50, NULL) == NP_R7_ERR_FULL);
    }
}

static void test_negotiate(void)
{
    np_r7_negotiation_t neg;
    np_r7_registry_init(&g_reg);
    CHECK(np_r7_register(&g_reg, "weak", NP_DC_CUSTOM,
                         NP_R7_CAP_PSEUDOCODE, "", 30, NULL) == NP_R7_OK);
    CHECK(np_r7_register(&g_reg, "strong", NP_DC_GHIDRA,
                         NP_R7_CAP_PSEUDOCODE | NP_R7_CAP_SYMBOLS |
                         NP_R7_CAP_OFFSETMAP | NP_R7_CAP_LOCALONLY,
                         "", 88, NULL) == NP_R7_OK);
    /* 无后端 */
    {
        np_r7_registry_t empty;
        np_r7_registry_init(&empty);
        CHECK(np_r7_negotiate(&empty, NP_R7_CAP_PSEUDOCODE, &neg) == NP_R7_ERR_NOBACKEND);
        CHECK(neg.chosen_index == -1);
    }
    /* 无覆盖 */
    CHECK(np_r7_negotiate(&g_reg, NP_R7_CAP_DEBUG, &neg) == NP_R7_ERR_NOMATCH);
    CHECK(neg.chosen_index == -1);
    /* 覆盖最多 + 置信度最高 -> strong */
    CHECK(np_r7_negotiate(&g_reg,
                          NP_R7_CAP_PSEUDOCODE | NP_R7_CAP_SYMBOLS | NP_R7_CAP_OFFSETMAP,
                          &neg) == NP_R7_OK);
    CHECK(neg.chosen_index == 1);
    CHECK(neg.ok == true);
    CHECK(neg.missing == 0);
    CHECK(neg.conf == 88);
    CHECK(np_r7_dc_backend_for(&g_reg, &neg) == NP_DC_GHIDRA);
    /* 部分覆盖：缺 debug/local-only -> fail-closed */
    CHECK(np_r7_negotiate(&g_reg,
                          NP_R7_CAP_PSEUDOCODE | NP_R7_CAP_DEBUG | NP_R7_CAP_LOCALONLY,
                          &neg) == NP_R7_OK);
    CHECK(neg.chosen_index == 1);
    CHECK(neg.ok == false);
    CHECK((neg.missing & NP_R7_CAP_DEBUG) != 0);
    CHECK((neg.missing & NP_R7_CAP_LOCALONLY) == 0);
    /* 同覆盖比置信度 */
    CHECK(np_r7_register(&g_reg, "strong2", NP_DC_CUSTOM,
                         NP_R7_CAP_PSEUDOCODE | NP_R7_CAP_SYMBOLS |
                         NP_R7_CAP_OFFSETMAP | NP_R7_CAP_LOCALONLY,
                         "", 90, NULL) == NP_R7_OK);
    CHECK(np_r7_negotiate(&g_reg,
                          NP_R7_CAP_PSEUDOCODE | NP_R7_CAP_SYMBOLS | NP_R7_CAP_OFFSETMAP,
                          &neg) == NP_R7_OK);
    CHECK(neg.chosen_index == 2);
    CHECK(neg.conf == 90);
    CHECK(np_r7_dc_backend_for(&g_reg, &neg) == NP_DC_CUSTOM);
    /* 参数错误 */
    CHECK(np_r7_negotiate(&g_reg, NP_R7_CAP_PSEUDOCODE, NULL) == NP_R7_ERR_ARG);
    CHECK(np_r7_dc_backend_for(NULL, &neg) == NP_DC_CUSTOM);
}

static void test_import_basic(void)
{
    const char *text =
        "# 外部分析器输出\n"
        "func main @0x1000\n"
        "@0x1000 push rbp\n"
        "@off:0x1004 mov rbp, rsp\n"
        "  call helper   \n"
        "func helper @0x2000\n"
        "0x2004 <g_counter>:\n"
        "@0x2008 ret\n";
    /* 注：0x2004 <g_counter>: 不是合法函数头（含 < >），应被当无锚点行归入 helper。 */
    CHECK(np_r7_import(text, "Ghidra-headless", "sample.bin", &g_r) == NP_R7_OK);
    CHECK(g_r.nfuncs == 2);
    CHECK(strcmp(g_r.funcs[0].name, "main") == 0);
    CHECK(g_r.funcs[0].addr == 0x1000);
    CHECK(g_r.funcs[0].nlines == 3);
    CHECK(g_r.funcs[0].lines[0].offset == 0x1000);
    CHECK(strcmp(g_r.funcs[0].lines[0].text, "push rbp") == 0);
    CHECK(g_r.funcs[0].lines[1].offset == 0x1004);
    CHECK(strcmp(g_r.funcs[0].lines[1].text, "mov rbp, rsp") == 0);
    CHECK(g_r.funcs[0].lines[2].offset == SIZE_MAX);
    CHECK(strcmp(g_r.funcs[0].lines[2].text, "call helper") == 0);
    CHECK(g_r.funcs[1].addr == 0x2000);
    CHECK(g_r.funcs[1].nlines == 2);
    CHECK(strcmp(g_r.funcs[1].lines[0].text, "0x2004 <g_counter>:") == 0);  /* 非法头降级为无锚点正文 */
    CHECK(g_r.nlines_total == 5);
    CHECK(g_r.nskipped == 0);  /* 注释行被忽略不算 skipped；非法头行作为正文保留 */
    CHECK(g_r.candidate == true);
    CHECK(g_r.truncated == false);
    CHECK(strcmp(g_r.backend, "Ghidra-headless") == 0);
    CHECK(strcmp(g_r.source, "sample.bin") == 0);
    CHECK(strstr(g_r.note, "Patch Job") != NULL);
}

static void test_import_objdump_header(void)
{
    const char *text =
        "0x400510 main\n"
        "@0x400510 xor eax, eax\n"
        "0x400520 helper\n"
        "@0x400520 ret\n";
    CHECK(np_r7_import(text, "objdump", "x.exe", &g_r) == NP_R7_OK);
    CHECK(g_r.nfuncs == 2);
    CHECK(strcmp(g_r.funcs[0].name, "main") == 0);
    CHECK(g_r.funcs[0].addr == 0x400510);
    CHECK(strcmp(g_r.funcs[1].name, "helper") == 0);
    CHECK(g_r.funcs[1].addr == 0x400520);
    CHECK(g_r.nskipped == 0);
}

static void test_import_strict_hex(void)
{
    /* garbage 地址必须被拒绝：不能像 strtoull 那样误读为 0 */
    const char *text =
        "func bad @0xgarbage\n"
        "func good @0x1000\n"
        "@0xZZZZ not-a-line\n"
        "@0x1000 ok\n";
    CHECK(np_r7_import(text, "test", "x", &g_r) == NP_R7_OK);
    CHECK(g_r.nfuncs == 1);
    CHECK(strcmp(g_r.funcs[0].name, "good") == 0);
    CHECK(g_r.funcs[0].nlines == 1);
    CHECK(strcmp(g_r.funcs[0].lines[0].text, "ok") == 0);
    CHECK(g_r.nskipped == 2);  /* bad 头 + 非法锚点行 */
}

static void test_import_skip_and_edges(void)
{
    /* 无当前函数的行跳过；注释/空行忽略；非法锚点但正文非空作为普通行 */
    const char *text =
        "orphan line\n"
        "; comment\n"
        "# comment2\n"
        "\n"
        "func f @0x10\n"
        "@0x1\n"          /* 锚点后空正文 -> skipped */
        "@badprefix body\n"; /* 非法锚点 -> 普通行 */
    CHECK(np_r7_import(text, "t", "s", &g_r) == NP_R7_OK);
    CHECK(g_r.nfuncs == 1);
    CHECK(g_r.funcs[0].nlines == 1);
    CHECK(strcmp(g_r.funcs[0].lines[0].text, "@badprefix body") == 0);
    CHECK(g_r.nskipped == 2);  /* orphan + @0x1 空正文 */
    /* 参数错误 */
    CHECK(np_r7_import(NULL, "t", "s", &g_r) == NP_R7_ERR_ARG);
    CHECK(np_r7_import("func f @0x1\n", "t", "s", NULL) == NP_R7_ERR_ARG);
}

static void test_import_truncation(void)
{
    char text[NP_R7_MAX_LINE * 4];
    size_t used = 0;
    int i;
    /* 25 个函数（上限 32），先测函数数截断用 40 个 */
    used = 0;
    for (i = 0; i < 40; i++) {
        used += (size_t)snprintf(text + used, sizeof text - used, "func f%d @0x%x\n", i, i * 0x10);
    }
    CHECK(np_r7_import(text, "t", "s", &g_r) == NP_R7_OK);
    CHECK(g_r.nfuncs == NP_R7_MAX_FUNCS);
    CHECK(g_r.truncated == true);
    /* 单函数行截断 */
    used = 0;
    used += (size_t)snprintf(text + used, sizeof text - used, "func f @0x1\n");
    for (i = 0; i < 20; i++) {
        used += (size_t)snprintf(text + used, sizeof text - used, "@0x%x L%d\n", i, i);
    }
    CHECK(np_r7_import(text, "t", "s", &g_r) == NP_R7_OK);
    CHECK(g_r.funcs[0].nlines == NP_R7_MAX_LINES);
    CHECK(g_r.funcs[0].truncated == true);
}

static void test_lookup(void)
{
    const char *text =
        "func main @0x1000\n"
        "@0x1000 ret\n"
        "func helper @0x2000\n";
    const np_r7_func_t *f;
    CHECK(np_r7_import(text, "t", "s", &g_r) == NP_R7_OK);
    f = np_r7_func_for_addr(&g_r, 0x1000);
    CHECK(f != NULL && strcmp(f->name, "main") == 0);
    f = np_r7_func_for_addr(&g_r, 0x9999);
    CHECK(f == NULL);
    f = np_r7_func_for_name(&g_r, "helper");
    CHECK(f != NULL && f->addr == 0x2000);
    CHECK(np_r7_func_for_name(&g_r, "nope") == NULL);
    CHECK(np_r7_func_for_addr(NULL, 0) == NULL);
    CHECK(np_r7_func_for_name(&g_r, NULL) == NULL);
}

static void test_context_render(void)
{
    np_r7_negotiation_t neg;
    const char *text =
        "func main @0x1000\n"
        "@0x1000 push rbp\n";
    np_r7_registry_init(&g_reg);
    CHECK(np_r7_register(&g_reg, "Ghidra", NP_DC_GHIDRA,
                         NP_R7_CAP_PSEUDOCODE | NP_R7_CAP_OFFSETMAP,
                         "11", 80, NULL) == NP_R7_OK);
    CHECK(np_r7_negotiate(&g_reg,
                          NP_R7_CAP_PSEUDOCODE | NP_R7_CAP_OFFSETMAP | NP_R7_CAP_DEBUG,
                          &neg) == NP_R7_OK);
    CHECK(np_r7_import(text, "Ghidra", "s", &g_r) == NP_R7_OK);
    CHECK(np_r7_build_context(&g_reg, &neg, &g_r, g_buf, sizeof g_buf) > 0);
    CHECK(strstr(g_buf, "Ghidra") != NULL);
    CHECK(strstr(g_buf, "缺失能力") != NULL);
    CHECK(strstr(g_buf, "debug") != NULL);
    CHECK(strstr(g_buf, "0x1000") != NULL);
    CHECK(strstr(g_buf, "main") != NULL);
    CHECK(np_r7_build_context(NULL, NULL, NULL, g_buf, sizeof g_buf) > 0);
    CHECK(np_r7_build_context(&g_reg, &neg, &g_r, NULL, 0) == -1);

    CHECK(np_r7_render(&g_reg, &neg, &g_r, g_buf, sizeof g_buf) > 0);
    CHECK(strstr(g_buf, "# R7 深度分析器扩展报告") != NULL);
    CHECK(strstr(g_buf, "已注册后端") != NULL);
    CHECK(strstr(g_buf, "能力协商") != NULL);
    CHECK(strstr(g_buf, "未完全满足") != NULL);
    CHECK(strstr(g_buf, "导入结果") != NULL);
    CHECK(strstr(g_buf, "0x1000 main") != NULL);
    CHECK(strstr(g_buf, "@0x1000 push rbp") != NULL);
    CHECK(strstr(g_buf, "候选·待确认") != NULL);
    CHECK(np_r7_render(NULL, NULL, NULL, g_buf, sizeof g_buf) > 0);
    CHECK(np_r7_render(&g_reg, &neg, &g_r, NULL, 0) == -1);
}

int main(void)
{
    test_status_names();
    test_cap_names();
    test_caps_text();
    test_register();
    test_negotiate();
    test_import_basic();
    test_import_objdump_header();
    test_import_strict_hex();
    test_import_skip_and_edges();
    test_import_truncation();
    test_lookup();
    test_context_render();
    printf("R7 tests: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
