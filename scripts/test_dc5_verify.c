/* scripts/test_dc5_verify.c — DC5 V0–V3 分级等价验证门面测试.
 * 上下文/回填解析/V0-V3 决策/V3 不标等价/不可信/只读/渲染/失败路径。
 */
#include "np_dc5.h"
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

typedef struct {
    np_disasm_insn_t ins[10];
    np_cfg_graph_t cfg;
    np_dc_result_t dc;
    np_dc2_result_t dc2;
    size_t n;
} fixture_t;

static void fixture_init(fixture_t *fx)
{
    memset(fx, 0, sizeof(*fx));
    fx->ins[0] = mk(0, 0x401000, "push rbp");
    fx->ins[1] = mk(1, 0x401001, "mov rbp,rsp");
    fx->ins[2] = mk(2, 0x401004, "cmp eax,0x1");
    fx->ins[3] = mk(3, 0x401006, "je 401010");
    fx->ins[4] = mk(4, 0x401008, "call 401020");
    fx->ins[5] = mk(5, 0x40100d, "jmp 401015");
    fx->ins[6] = mk(6, 0x401010, "mov eax,0x2");
    fx->ins[7] = mk(7, 0x401015, "pop rbp");
    fx->ins[8] = mk(8, 0x401016, "ret");
    fx->n = 9;
    CHECK(np_cfg_build(fx->ins, fx->n, NP_PARCH_X64, NULL, NULL, &fx->cfg)
          == NP_CFG_OK);
    CHECK(np_dc_generate_builtin(fx->ins, fx->n, &fx->cfg, 0, "sample.bin",
                                 &fx->dc) == NP_DC_OK);
    CHECK(np_dc2_generate_builtin(&fx->dc, NP_DC2_C, "sample.bin",
                                  &fx->dc2) == NP_DC2_OK);
}

static const char *const KP[] = { "return", "call", "cmp" };

static void test_names(void)
{
    CHECK_STR(np_dc5_status_name(NP_DC5_OK), "OK");
    CHECK_STR(np_dc5_status_name(NP_DC5_ERR_ARG), "ARG");
    CHECK_STR(np_dc5_status_name(NP_DC5_ERR_FULL), "FULL");
    CHECK_STR(np_dc5_status_name(NP_DC5_ERR_PARSE), "PARSE");
}

static void test_context(void)
{
    fixture_t fx;
    char ctx[NP_DC5_MAX_CTX];
    int n;
    fixture_init(&fx);
    n = np_dc5_build_context(&fx.dc, &fx.dc2, NP_DEQ_V2_BEHAVIOUR,
                             ctx, sizeof(ctx));
    CHECK(n > 0);
    CHECK(strstr(ctx, "DC5 分级等价验证") != NULL);
    CHECK(strstr(ctx, "候选·未验证") != NULL);
    CHECK(strstr(ctx, "V0 重汇编比对字节") != NULL);
    CHECK(strstr(ctx, "V3 人工审查") != NULL);
    CHECK(strstr(ctx, "sub_401000") != NULL);
    CHECK(strstr(ctx, "0x401000") != NULL);
    CHECK(strstr(ctx, "V0:PASS:detail") == NULL);  /* 格式示例是 V0:PASS:逐字节一致 */
    CHECK(strstr(ctx, "逐字节一致") != NULL);
    CHECK(strstr(ctx, "不在本机执行样本") != NULL);
    CHECK(strstr(ctx, "V3 人工审查通过只能标") != NULL);
    /* 失败路径 */
    CHECK(np_dc5_build_context(NULL, &fx.dc2, NP_DEQ_V2_BEHAVIOUR, ctx, sizeof(ctx)) == -1);
    CHECK(np_dc5_build_context(&fx.dc, &fx.dc2, NP_DEQ_V2_BEHAVIOUR, ctx, 8) == -1);
}

static void test_parse(void)
{
    char text[512];
    np_dc5_check_t out[8];
    int n;
    fixture_t fx;
    fixture_init(&fx);

    memcpy(text,
        "V0:PASS:逐字节一致\n"
        "V1:PASS:指令与 CFG 一致\n"
        "V2:FAIL:差分第3组输入不一致\n"
        "noise line without colons\n"
        "V3:PASS:已人工审查\n",
        strlen("V0:PASS:逐字节一致\n"
               "V1:PASS:指令与 CFG 一致\n"
               "V2:FAIL:差分第3组输入不一致\n"
               "noise line without colons\n"
               "V3:PASS:已人工审查\n") + 1);
    n = np_dc5_parse_results(text, out, 8);
    CHECK(n == 4);                       /* 忽略 noise 行 */
    CHECK(out[0].level == NP_DEQ_V0_REASSEMBLY && out[0].passed);
    CHECK(strstr(out[0].detail, "逐字节一致") != NULL);
    CHECK(out[1].level == NP_DEQ_V1_RECOMPILE && out[1].passed);
    CHECK(out[2].level == NP_DEQ_V2_BEHAVIOUR && !out[2].passed);
    CHECK(out[3].level == NP_DEQ_V3_HUMAN && out[3].passed);

    /* 断言解析不修改输入（只读） */
    CHECK(strstr(text, "noise line without colons") != NULL);
    CHECK(text[strlen(text) - 1] == '\n' || text[0] == 'V');

    /* PASS/FAIL 大小写不敏感；未识别结论按 FAIL（fail-closed） */
    memcpy(text, "v0:pass:ok\nV1:UNKNOWN:something\nV2:PASS:maybe\n",
           strlen("v0:pass:ok\nV1:UNKNOWN:something\nV2:PASS:maybe\n") + 1);
    n = np_dc5_parse_results(text, out, 8);
    CHECK(n == 3);
    CHECK(out[0].passed);                /* pass 小写 */
    CHECK(!out[1].passed);               /* UNKNOWN → FAIL */
    CHECK(out[2].passed);

    CHECK(np_dc5_parse_results(NULL, out, 8) == 0);
    CHECK(np_dc5_parse_results("V0:PASS:ok", NULL, 8) == 0);
    CHECK(np_dc5_parse_results("V0:PASS:ok", out, 0) == 0);
}

static void test_verify_v2_equivalent(void)
{
    fixture_t fx;
    np_dc5_check_t checks[4];
    np_dc5_result_t r;
    np_deq_golden_t g;
    int n;
    fixture_init(&fx);
    n = np_dc5_parse_results("V0:PASS:字节一致\nV1:PASS:指令一致\nV2:PASS:差分3/3通过\n",
                             checks, 4);
    CHECK(n == 3);
    g = np_deq_make_golden("x64", "sub_401000", KP, 3);
    CHECK(np_dc5_verify(&fx.dc, &fx.dc2, NP_DEQ_V2_BEHAVIOUR, checks, n,
                        &g, KP, 3, "", &r) == NP_DC5_OK);
    CHECK(r.deq.verdict == NP_DEQ_EQUIVALENT);
    CHECK(r.deq.golden_matched);
    CHECK(r.deq.achieved_level == NP_DEQ_V2_BEHAVIOUR);
    CHECK(r.candidate == true);          /* 恒候选，不声称原始源码 */
    CHECK(r.nparsed == 3);
    CHECK_STR(r.func_name, "sub_401000");
    CHECK(r.func_addr == 0x401000);
    CHECK(strstr(r.candidate_sig, "sub_401000") != NULL);
}

static void test_verify_v3_unverified(void)
{
    fixture_t fx;
    np_dc5_check_t checks[4];
    np_dc5_result_t r;
    np_deq_golden_t g;
    int n;
    char md[NP_DC5_MAX_RENDER];
    fixture_init(&fx);
    n = np_dc5_parse_results(
        "V0:PASS:字节一致\nV1:PASS:指令一致\nV2:PASS:差分通过\nV3:PASS:人工审查完成\n",
        checks, 4);
    CHECK(n == 4);
    g = np_deq_make_golden("x64", "sub_401000", KP, 3);
    CHECK(np_dc5_verify(&fx.dc, &fx.dc2, NP_DEQ_V3_HUMAN, checks, n,
                        &g, KP, 3, "", &r) == NP_DC5_OK);
    /* 蓝图 L869：V3 通过也只能是未验证候选 */
    CHECK(r.deq.verdict == NP_DEQ_UNVERIFIED);
    CHECK(r.deq.achieved_level == NP_DEQ_V3_HUMAN);
    CHECK(strstr(r.deq.known_gaps, "未验证候选") != NULL);
    CHECK(np_dc5_render(&r, md, sizeof(md)) > 0);
    CHECK(strstr(md, "未验证候选") != NULL);
}

static void test_verify_untrustworthy(void)
{
    fixture_t fx;
    np_dc5_check_t checks[4];
    np_dc5_result_t r;
    int n;
    fixture_init(&fx);
    /* V2 差异未解释（detail 为空）→ 不可信 */
    n = np_dc5_parse_results("V0:PASS:字节一致\nV1:PASS:指令一致\nV2:FAIL:\n", checks, 4);
    CHECK(n == 3);
    CHECK(checks[2].detail[0] == '\0');
    CHECK(np_dc5_verify(&fx.dc, &fx.dc2, NP_DEQ_V2_BEHAVIOUR, checks, n,
                        NULL, NULL, 0, "", &r) == NP_DC5_OK);
    CHECK(r.deq.verdict == NP_DEQ_NOT_EQUIVALENT);
    CHECK(r.deq.untrustworthy == true);
    CHECK(strstr(r.deq.known_gaps, "不可信") != NULL);
}

static void test_verify_missing_level(void)
{
    fixture_t fx;
    np_dc5_check_t checks[4];
    np_dc5_result_t r;
    np_deq_golden_t g;
    int n;
    fixture_init(&fx);
    /* 只回填 V2，缺 V0/V1 → fail-closed 停在 V0（不可信） */
    n = np_dc5_parse_results("V2:PASS:差分通过\n", checks, 4);
    CHECK(n == 1);
    g = np_deq_make_golden("x64", "sub_401000", KP, 3);
    CHECK(np_dc5_verify(&fx.dc, &fx.dc2, NP_DEQ_V2_BEHAVIOUR, checks, n,
                        &g, KP, 3, "", &r) == NP_DC5_OK);
    CHECK(r.deq.verdict == NP_DEQ_NOT_EQUIVALENT);
    CHECK(r.deq.untrustworthy == true);
    CHECK(r.deq.achieved_level == NP_DEQ_LEVEL_NONE);
    CHECK(r.deq.nchecks == 1);           /* V0 失败即停 */
}

static void test_readonly(void)
{
    fixture_t fx;
    np_dc5_check_t checks[4];
    np_dc5_result_t r;
    np_dc_result_t dc_before;
    np_dc2_result_t dc2_before;
    int n;
    fixture_init(&fx);
    dc_before = fx.dc;
    dc2_before = fx.dc2;
    n = np_dc5_parse_results("V0:PASS:字节一致\nV1:PASS:指令一致\nV2:PASS:差分通过\n",
                             checks, 4);
    CHECK(np_dc5_verify(&fx.dc, &fx.dc2, NP_DEQ_V2_BEHAVIOUR, checks, n,
                        NULL, NULL, 0, "", &r) == NP_DC5_OK);
    CHECK(memcmp(&dc_before, &fx.dc, sizeof(dc_before)) == 0);
    CHECK(memcmp(&dc2_before, &fx.dc2, sizeof(dc2_before)) == 0);
}

static void test_failure(void)
{
    fixture_t fx;
    np_dc5_result_t r;
    char md[NP_DC5_MAX_RENDER];
    fixture_init(&fx);
    CHECK(np_dc5_verify(NULL, &fx.dc2, NP_DEQ_V2_BEHAVIOUR, NULL, 0,
                        NULL, NULL, 0, "", &r) == NP_DC5_ERR_ARG);
    CHECK(np_dc5_verify(&fx.dc, &fx.dc2, NP_DEQ_V2_BEHAVIOUR, NULL, 0,
                        NULL, NULL, 0, "", &r) == NP_DC5_ERR_PARSE);
    CHECK(np_dc5_render(NULL, md, sizeof(md)) == -1);
}

int main(void)
{
    test_names();
    test_context();
    test_parse();
    test_verify_v2_equivalent();
    test_verify_v3_unverified();
    test_verify_untrustworthy();
    test_verify_missing_level();
    test_readonly();
    test_failure();
    printf("DC5 test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
