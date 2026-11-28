/* scripts/test_dc3_typeinfer.c — DC3 类型与函数签名推断测试.
 * 名称/签名推断/证据/置信度/不写符号表/只读/查询/渲染/失败路径。
 */
#include "np_dc3.h"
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

/* 构造一个 x64 函数：两个 int 参数、一个字符串指针参数、栈槽、cmp 常量、
 * eax 返回。用于验证寄存器宽度/字符串引用/struct/enum 推断。 */
static size_t build_sample(np_disasm_insn_t ins[16])
{
    ins[0]  = mk(0,  0x401000, "push rbp");
    ins[1]  = mk(1,  0x401001, "mov rbp,rsp");
    ins[2]  = mk(2,  0x401004, "mov edi,0x5");          /* arg0 int */
    ins[3]  = mk(3,  0x401006, "lea rsi,[rip+0x2ff0]"); /* arg1 char* (字符串引用) */
    ins[4]  = mk(4,  0x40100d, "mov edx,0x1");          /* arg2 int */
    ins[5]  = mk(5,  0x40100f, "mov QWORD PTR [rbp-0x8],rdi"); /* 栈槽 8 */
    ins[6]  = mk(6,  0x401013, "mov QWORD PTR [rbp-0x10],rsi"); /* 栈槽 16 */
    ins[7]  = mk(7,  0x401017, "mov DWORD PTR [rbp-0x14],edx"); /* 栈槽 20 */
    ins[8]  = mk(8,  0x40101b, "cmp eax,0x1");
    ins[9]  = mk(9,  0x40101e, "cmp eax,0x2");
    ins[10] = mk(10, 0x401021, "cmp eax,0x3");
    ins[11] = mk(11, 0x401024, "mov eax,0x0");          /* int 返回 */
    ins[12] = mk(12, 0x401029, "pop rbp");
    ins[13] = mk(13, 0x40102a, "ret");
    return 14;
}

typedef struct {
    np_disasm_insn_t ins[16];
    np_cfg_graph_t cfg;
    np_dc_result_t dc;
    size_t n;
} fixture_t;

static void fixture_init(fixture_t *fx)
{
    memset(fx, 0, sizeof(*fx));
    fx->n = build_sample(fx->ins);
    CHECK(np_cfg_build(fx->ins, fx->n, NP_PARCH_X64, NULL, NULL, &fx->cfg)
          == NP_CFG_OK);
    CHECK(np_dc_generate_builtin(fx->ins, fx->n, &fx->cfg, 0, "sample.bin",
                                 &fx->dc) == NP_DC_OK);
}

static void test_names(void)
{
    CHECK_STR(np_dc3_status_name(NP_DC3_OK), "OK");
    CHECK_STR(np_dc3_status_name(NP_DC3_ERR_ARG), "ARG");
    CHECK_STR(np_dc3_status_name(NP_DC3_ERR_NOFUNC), "NOFUNC");
    CHECK_STR(np_dc3_status_name(NP_DC3_ERR_FULL), "FULL");
    CHECK_STR(np_dc3_type_name(NP_DC3_TY_VOID), "void");
    CHECK_STR(np_dc3_type_name(NP_DC3_TY_INT), "int");
    CHECK_STR(np_dc3_type_name(NP_DC3_TY_CHARPTR), "char *");
    CHECK_STR(np_dc3_type_name(NP_DC3_TY_STRUCT), "struct candidate");
    CHECK_STR(np_dc3_type_name(NP_DC3_TY_ENUM), "enum candidate");
    CHECK_STR(np_dc3_evidence_kind_name(NP_DC3_EV_RET_REG), "返回值寄存器");
    CHECK_STR(np_dc3_evidence_kind_name(NP_DC3_EV_ARG_REG), "参数寄存器宽度");
    CHECK_STR(np_dc3_evidence_kind_name(NP_DC3_EV_STR_REF), "字符串引用");
}

static void test_infer(void)
{
    fixture_t fx;
    np_dc3_result_t r;
    int i, j;
    int found_int = 0, found_charptr = 0, found_struct = 0;
    int found_enum = 0, found_ret = 0, found_ev = 0;
    fixture_init(&fx);

    CHECK(np_dc3_infer(fx.ins, fx.n, &fx.cfg, 0, &fx.dc, "sample.bin", &r)
          == NP_DC3_OK);
    CHECK_STR(r.source, "sample.bin");
    CHECK(r.func_addr == 0x401000);
    CHECK(r.ninfers >= 5);
    CHECK(r.nparams >= 2);
    CHECK_STR(r.func_name, "sub_401000");

    /* 返回类型应为 int（mov eax,0x0 先于 ret） */
    CHECK(r.ret_type == NP_DC3_TY_INT);
    CHECK(r.signature[0] != '\0');
    CHECK(strstr(r.signature, "sub_401000") != NULL);

    /* 每条推断：候选恒 true、不写符号表恒 false、有证据、置信度合法 */
    for (i = 0; i < r.ninfers; i++) {
        const np_dc3_infer_t *in = &r.infers[i];
        CHECK(in->candidate == true);
        CHECK(in->in_symbol_table == false);
        CHECK(in->conf >= 0 && in->conf <= 100);
        CHECK(in->nevidence >= 1 && in->nevidence <= NP_DC3_MAX_EVID);
        for (j = 0; j < in->nevidence; j++) {
            const np_dc3_evidence_t *ev = &in->ev[j];
            CHECK(ev->offset != (size_t)-1);
            CHECK(ev->addr >= 0x401000);
            CHECK(ev->text[0] != '\0');
            found_ev++;
        }
        if (in->type == NP_DC3_TY_INT) found_int++;
        if (in->type == NP_DC3_TY_CHARPTR) found_charptr++;
        if (in->type == NP_DC3_TY_STRUCT) found_struct++;
        if (in->type == NP_DC3_TY_ENUM) found_enum++;
        if (strcmp(in->subject, "return") == 0) found_ret++;
    }
    CHECK(found_int >= 1);
    CHECK(found_charptr >= 1);
    CHECK(found_struct >= 1);
    CHECK(found_enum >= 1);
    CHECK(found_ret == 1);
    CHECK(found_ev >= 5);
}

static void test_readonly(void)
{
    fixture_t fx;
    np_dc3_result_t r;
    np_disasm_insn_t before[16];
    fixture_init(&fx);
    memcpy(before, fx.ins, sizeof(before));

    CHECK(np_dc3_infer(fx.ins, fx.n, &fx.cfg, 0, &fx.dc, "sample.bin", &r)
          == NP_DC3_OK);
    CHECK(memcmp(before, fx.ins, sizeof(before)) == 0);
}

static void test_query_render(void)
{
    fixture_t fx;
    np_dc3_result_t r;
    char md[NP_DC3_MAX_RENDER];
    size_t off;
    int idx;
    fixture_init(&fx);
    CHECK(np_dc3_infer(fx.ins, fx.n, &fx.cfg, 0, &fx.dc, "sample.bin", &r)
          == NP_DC3_OK);

    /* 用第一条证据的 offset 反查推断 */
    off = r.infers[0].ev[0].offset;
    idx = np_dc3_infer_for_offset(&r, off);
    CHECK(idx >= 0 && idx < r.ninfers);
    CHECK(np_dc3_infer_for_offset(&r, (size_t)-1) == -1);

    CHECK(np_dc3_render(&r, md, sizeof(md)) > 0);
    CHECK(strstr(md, "类型与函数签名推断") != NULL);
    CHECK(strstr(md, "候选·待确认") != NULL);
    CHECK(strstr(md, "未写入符号表") != NULL);
    CHECK(strstr(md, "sub_401000") != NULL);
}

static void test_failure(void)
{
    np_dc3_result_t r;
    np_disasm_insn_t one[1];
    np_cfg_graph_t badcfg;
    memset(one, 0, sizeof(one));
    one[0] = mk(0, 0x401000, "ret");
    CHECK(np_dc3_infer(NULL, 1, NULL, 0, NULL, "x", &r) == NP_DC3_ERR_ARG);
    CHECK(np_dc3_infer(one, 0, NULL, 0, NULL, "x", &r) == NP_DC3_ERR_ARG);
    /* 函数起点超出指令数 → NOFUNC */
    memset(&badcfg, 0, sizeof(badcfg));
    badcfg.nfuncs = 1;
    badcfg.funcs[0].start_insn = 99;
    badcfg.funcs[0].end_insn = 99;
    CHECK(np_dc3_infer(one, 1, &badcfg, 0, NULL, "x", &r) == NP_DC3_ERR_NOFUNC);
    CHECK(np_dc3_render(NULL, (char *)r.infers, sizeof(r.infers)) == -1);
}

int main(void)
{
    test_names();
    test_infer();
    test_readonly();
    test_query_render();
    test_failure();
    printf("DC3 test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
