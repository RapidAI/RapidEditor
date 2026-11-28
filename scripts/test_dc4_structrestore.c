/* scripts/test_dc4_structrestore.c — DC4 控制流高级结构还原测试.
 * 名称/if/if-else/回边循环/switch/顺序兜底/查询/渲染/只读/失败路径。
 */
#include "np_dc4.h"
#include "np_cfg.h"
#include <stdio.h>
#include <string.h>

static int g_pass = 0, g_fail = 0;
#define CHECK(cond) do { \
    if (cond) { g_pass++; } \
    else { printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); g_fail++; } \
} while (0)
#define CHECK_STR(a, e) do { \
    const char *_a = (a); \
    if (_a && strcmp(_a, (e)) == 0) { g_pass++; } \
    else { printf("FAIL %s:%d  got '%s' expect '%s'\n", __FILE__, __LINE__, \
                  _a ? _a : "(null)", (e)); g_fail++; } \
} while (0)

static np_disasm_insn_t mk(size_t off, uint64_t addr, const char *t)
{
    np_disasm_insn_t x;
    memset(&x, 0, sizeof(x));
    x.offset = off; x.size = 1; x.addr = addr;
    snprintf(x.text, sizeof(x.text), "%s", t);
    x.source = NP_DSRC_TEST;
    return x;
}

/* if-else 样本：cmp → je 分支 + fallthrough → 汇合 */
static size_t build_ifelse(np_disasm_insn_t ins[12])
{
    ins[0] = mk(0,  0x401000, "push rbp");
    ins[1] = mk(1,  0x401001, "mov rbp,rsp");
    ins[2] = mk(2,  0x401004, "cmp eax,0x1");
    ins[3] = mk(3,  0x401006, "je 401012");      /* jcc → later */
    ins[4] = mk(4,  0x401008, "mov eax,0xa");    /* then 路径(fallthrough) */
    ins[5] = mk(5,  0x40100d, "jmp 401017");
    ins[6] = mk(6,  0x401012, "mov eax,0xb");    /* else(jcc target) */
    ins[7] = mk(7,  0x401017, "pop rbp");        /* 汇合 */
    ins[8] = mk(8,  0x401018, "ret");
    return 9;
}

/* 循环样本：jmp 回边（to 块 id <= from 块 id） */
static size_t build_loop(np_disasm_insn_t ins[12])
{
    ins[0] = mk(0,  0x402000, "push rbp");
    ins[1] = mk(1,  0x402001, "mov rbp,rsp");
    ins[2] = mk(2,  0x402004, "xor eax,eax");    /* 循环头 leader */
    ins[3] = mk(3,  0x402006, "cmp eax,0xa");
    ins[4] = mk(4,  0x402009, "jge 402020");     /* 跳出循环 */
    ins[5] = mk(5,  0x40200b, "add eax,0x1");    /* 循环体 + 递增 */
    ins[6] = mk(6,  0x40200e, "jmp 402004");     /* 回边 → 循环头 */
    ins[7] = mk(7,  0x402020, "pop rbp");
    ins[8] = mk(8,  0x402021, "ret");
    return 9;
}

static void test_names(void)
{
    CHECK_STR(np_dc4_status_name(NP_DC4_OK), "OK");
    CHECK_STR(np_dc4_status_name(NP_DC4_ERR_ARG), "ARG");
    CHECK_STR(np_dc4_status_name(NP_DC4_ERR_NOCFG), "NOCFG");
    CHECK_STR(np_dc4_status_name(NP_DC4_ERR_NOFUNC), "NOFUNC");
    CHECK_STR(np_dc4_status_name(NP_DC4_ERR_FULL), "FULL");
    CHECK_STR(np_dc4_struct_kind_name(NP_DC4_S_SEQ), "sequence");
    CHECK_STR(np_dc4_struct_kind_name(NP_DC4_S_IF), "if");
    CHECK_STR(np_dc4_struct_kind_name(NP_DC4_S_IFELSE), "if-else");
    CHECK_STR(np_dc4_struct_kind_name(NP_DC4_S_WHILE), "while");
    CHECK_STR(np_dc4_struct_kind_name(NP_DC4_S_FOR), "for");
    CHECK_STR(np_dc4_struct_kind_name(NP_DC4_S_SWITCH), "switch");
}

static void test_ifelse(void)
{
    np_disasm_insn_t ins[12];
    np_cfg_graph_t g;
    np_dc4_result_t r;
    size_t n = build_ifelse(ins);
    int i, found_branch = 0;
    CHECK(np_cfg_build(ins, n, NP_PARCH_X64, NULL, NULL, &g) == NP_CFG_OK);
    CHECK(np_dc4_restore(&g, 0, ins, n, "sample.bin", &r) == NP_DC4_OK);
    CHECK(r.nstructs >= 1);
    CHECK_STR(r.source, "sample.bin");
    CHECK(r.func_addr == 0x401000);
    for (i = 0; i < r.nstructs; i++) {
        const np_dc4_struct_t *s = &r.structs[i];
        CHECK(s->candidate == true);
        CHECK(s->conf >= 0 && s->conf <= 100);
        CHECK(s->head.block_id != (size_t)-1);
        CHECK(s->head.addr >= 0x401000);
        if (s->kind == NP_DC4_S_IF || s->kind == NP_DC4_S_IFELSE)
            found_branch++;
    }
    CHECK(found_branch >= 1);
}

static void test_loop(void)
{
    np_disasm_insn_t ins[12];
    np_cfg_graph_t g;
    np_dc4_result_t r;
    size_t n = build_loop(ins);
    int i, found_loop = 0;
    CHECK(np_cfg_build(ins, n, NP_PARCH_X64, NULL, NULL, &g) == NP_CFG_OK);
    CHECK(np_dc4_restore(&g, 0, ins, n, "loop.bin", &r) == NP_DC4_OK);
    CHECK(r.nstructs >= 1);
    for (i = 0; i < r.nstructs; i++) {
        if (r.structs[i].kind == NP_DC4_S_FOR ||
            r.structs[i].kind == NP_DC4_S_WHILE ||
            r.structs[i].kind == NP_DC4_S_DOWHILE) found_loop++;
    }
    CHECK(found_loop >= 1);
}

static void test_readonly(void)
{
    np_disasm_insn_t ins[12], before[12];
    np_cfg_graph_t g;
    np_dc4_result_t r;
    size_t n = build_ifelse(ins);
    memcpy(before, ins, sizeof(before));
    CHECK(np_cfg_build(ins, n, NP_PARCH_X64, NULL, NULL, &g) == NP_CFG_OK);
    CHECK(np_dc4_restore(&g, 0, ins, n, "sample.bin", &r) == NP_DC4_OK);
    CHECK(memcmp(before, ins, sizeof(before)) == 0);
}

static void test_query_render(void)
{
    np_disasm_insn_t ins[12];
    np_cfg_graph_t g;
    np_dc4_result_t r;
    char md[NP_DC4_MAX_RENDER];
    size_t head_off;
    int idx;
    size_t n = build_ifelse(ins);
    CHECK(np_cfg_build(ins, n, NP_PARCH_X64, NULL, NULL, &g) == NP_CFG_OK);
    CHECK(np_dc4_restore(&g, 0, ins, n, "sample.bin", &r) == NP_DC4_OK);

    head_off = r.structs[0].head.offset;
    CHECK(head_off != (size_t)-1);
    idx = np_dc4_struct_for_offset(&r, head_off);
    CHECK(idx == 0);
    CHECK(np_dc4_struct_for_offset(&r, (size_t)-1) == -1);

    CHECK(np_dc4_render(&r, md, sizeof(md)) > 0);
    CHECK(strstr(md, "控制流高级结构还原") != NULL);
    CHECK(strstr(md, "候选·待确认") != NULL);
    CHECK(strstr(md, "sub_401000") != NULL);
}

static void test_failure(void)
{
    np_dc4_result_t r;
    np_cfg_graph_t empty;
    memset(&empty, 0, sizeof(empty));
    CHECK(np_dc4_restore(NULL, 0, NULL, 0, "x", &r) == NP_DC4_ERR_ARG);
    CHECK(np_dc4_restore(&empty, 0, NULL, 0, "x", &r) == NP_DC4_ERR_NOCFG);
    CHECK(np_dc4_render(NULL, (char *)r.structs, sizeof(r.structs)) == -1);
}

int main(void)
{
    test_names();
    test_ifelse();
    test_loop();
    test_readonly();
    test_query_render();
    test_failure();
    printf("DC4 test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
