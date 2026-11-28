/* scripts/test_dc2_sourcegen.c — DC2 AI 函数级高级源码生成测试.
 * 名称/上下文包/内置多语言模板/注入 AI 后端锚点映射/清洗/查询/渲染/失败/只读。
 */
#include "np_dc2.h"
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

/* 构造真实 DC1 候选（9 条 x64 指令）+ CFG，验证 DC1→DC2 链 */
static size_t build_sample(np_disasm_insn_t ins[9])
{
    ins[0] = mk(0, 0x401000, "push rbp");
    ins[1] = mk(1, 0x401001, "mov rbp,rsp");
    ins[2] = mk(2, 0x401004, "cmp eax,0x1");
    ins[3] = mk(3, 0x401006, "je 401010");
    ins[4] = mk(4, 0x401008, "call 401020");
    ins[5] = mk(5, 0x40100d, "jmp 401015");
    ins[6] = mk(6, 0x401010, "mov eax,0x2");
    ins[7] = mk(7, 0x401015, "pop rbp");
    ins[8] = mk(8, 0x401016, "ret");
    return 9;
}

typedef struct {
    np_disasm_insn_t ins[9];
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
    CHECK(fx->dc.nlines == 9);
}

static void test_names(void)
{
    CHECK_STR(np_dc2_status_name(NP_DC2_OK), "OK");
    CHECK_STR(np_dc2_status_name(NP_DC2_ERR_ARG), "ARG");
    CHECK_STR(np_dc2_status_name(NP_DC2_ERR_FULL), "FULL");
    CHECK_STR(np_dc2_status_name(NP_DC2_ERR_BACKEND), "BACKEND");
    CHECK_STR(np_dc2_status_name(NP_DC2_ERR_UNSUPPORTED), "UNSUPPORTED");
    CHECK_STR(np_dc2_lang_name(NP_DC2_C), "C");
    CHECK_STR(np_dc2_lang_name(NP_DC2_CPP), "C++");
    CHECK_STR(np_dc2_lang_name(NP_DC2_RUST), "Rust");
    CHECK_STR(np_dc2_lang_name(NP_DC2_PSEUDO), "pseudo-code");
}

static void test_context(void)
{
    fixture_t fx;
    char ctx[NP_DC2_MAX_CTX];
    int n;
    fixture_init(&fx);
    n = np_dc2_build_context(&fx.dc, &fx.cfg, ctx, sizeof(ctx));
    CHECK(n > 0);
    CHECK(strstr(ctx, "候选·待确认") != NULL);
    CHECK(strstr(ctx, "不上传二进制") != NULL);
    CHECK(strstr(ctx, "sample.bin") != NULL);
    CHECK(strstr(ctx, "sub_401000") != NULL);
    CHECK(strstr(ctx, "CFG：9 指令 / ") != NULL);
    CHECK(strstr(ctx, "基本块") != NULL);
    CHECK(strstr(ctx, "@0x401000") != NULL);
    CHECK(strstr(ctx, "@off:0x0") != NULL);
    CHECK(strstr(ctx, "rbp = rsp") != NULL);  /* DC1 已把 mov 映射为赋值 */
    CHECK(strstr(ctx, "不得声称") != NULL);
    CHECK(strstr(ctx, "DC5") != NULL);

    /* 无 CFG 时也要给出上下文（降级提示） */
    CHECK(np_dc2_build_context(&fx.dc, NULL, ctx, sizeof(ctx)) > 0);
    CHECK(strstr(ctx, "CFG：未提供对应函数摘要") != NULL);
    CHECK(np_dc2_build_context(&fx.dc, &fx.cfg, ctx, 16) == -1);
    CHECK(np_dc2_build_context(NULL, &fx.cfg, ctx, sizeof(ctx)) == -1);
}

static void test_builtin_langs(void)
{
    fixture_t fx;
    np_dc2_result_t r;
    char md[8192];
    int i;
    static const np_dc2_lang_t langs[4] = {
        NP_DC2_C, NP_DC2_CPP, NP_DC2_RUST, NP_DC2_PSEUDO
    };
    static const char *sigs[4] = {
        "int sub_401000(void) {",
        "auto sub_401000() -> int {",
        "fn sub_401000() -> i32 {",
        "sub_401000() {"
    };
    fixture_init(&fx);

    for (i = 0; i < 4; i++) {
        memset(&r, 0, sizeof(r));
        CHECK(np_dc2_generate_builtin(&fx.dc, langs[i], "sample.bin", &r)
              == NP_DC2_OK);
        CHECK(r.lang == langs[i]);
        CHECK(r.candidate);
        CHECK(!r.from_ai);
        CHECK(r.conf == 60);              /* DC1 的 70 被保守截到 60 */
        CHECK_STR(r.func_name, "sub_401000");
        CHECK_STR(r.source, "sample.bin");
        CHECK(r.func_addr == 0x401000);
        CHECK(r.nlines == 9);
        /* 继承 DC1 的 offset 映射 */
        CHECK(r.lines[0].offset == 0 && r.lines[0].addr == 0x401000);
        CHECK(r.lines[4].offset == 4 && r.lines[4].addr == 0x401008);
        CHECK(r.lines[8].offset == 8 && r.lines[8].addr == 0x401016);
        CHECK(strstr(r.code, sigs[i]) != NULL);
        CHECK(strstr(r.code, "候选·待确认") != NULL);
        CHECK(strstr(r.code, "非高级语言翻译") != NULL);
        CHECK(strstr(r.code, "未经 DC5 等价验证") != NULL);
        CHECK(strstr(r.code, "/* 0x401000 */ push rbp;") != NULL);
        CHECK(np_dc2_render(&r, md, sizeof(md)) > 0);
        CHECK(strstr(md, "内置签名模板") != NULL);
        CHECK(strstr(md, "1 | 0x0 | push rbp;") != NULL);
    }
}

/* 注入 AI 后端：输出带锚点 + 控制字符 + 无锚点行 */
typedef struct {
    int calls;
    np_dc2_lang_t seen_lang;
    char ctx[NP_DC2_MAX_CTX];
} backend_state_t;

static void fscpy_stub(char *dst, size_t cap, const char *src)
{
    size_t i = 0;
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    while (i + 1 < cap && src[i]) { dst[i] = src[i]; i++; }
    dst[i] = '\0';
}

static bool fake_ai(const char *context, np_dc2_lang_t lang,
                    char *out, size_t cap, void *user)
{
    backend_state_t *st = (backend_state_t *)user;
    st->calls++;
    st->seen_lang = lang;
    fscpy_stub(st->ctx, sizeof(st->ctx), context);
    (void)cap;
    snprintf(out, cap,
        "int sub_401000(void) {\x01\n"
        "  /* @0x401000 */ int v = 1;\n"
        "  /* @off:0x4 */ call_helper();\n"
        "  return 0;  /* 无锚点 */\n"
        "}\n");
    return true;
}

static bool fail_ai(const char *c, np_dc2_lang_t l, char *o, size_t cap, void *u)
{
    (void)c; (void)l; (void)o; (void)cap; (void)u; return false;
}

static bool empty_ai(const char *c, np_dc2_lang_t l, char *o, size_t cap, void *u)
{
    (void)c; (void)l; (void)u; if (cap) o[0] = '\0'; return true;
}

static void test_external(void)
{
    fixture_t fx;
    np_dc2_result_t r;
    backend_state_t st;
    char md[8192];
    fixture_init(&fx);
    memset(&st, 0, sizeof(st));

    CHECK(np_dc2_generate_external(&fx.dc, NP_DC2_CPP, fake_ai, &st,
                                   "sample.bin", &r) == NP_DC2_OK);
    CHECK(st.calls == 1);
    CHECK(st.seen_lang == NP_DC2_CPP);
    CHECK(strstr(st.ctx, "候选·待确认") != NULL); /* 回调确实收到上下文 */

    CHECK(r.lang == NP_DC2_CPP);
    CHECK(r.candidate);
    CHECK(r.from_ai);
    CHECK(r.conf == 50);
    CHECK_STR(r.func_name, "sub_401000");
    CHECK(r.nlines == 5);

    /* 锚点解析：@0x401000 → offset=0；@off:0x4 → offset=4, addr=0x401008 */
    CHECK_STR(r.lines[0].text, "int sub_401000(void) {");
    CHECK(r.lines[0].offset == (size_t)-1);
    CHECK(r.lines[1].offset == 0 && r.lines[1].addr == 0x401000);
    CHECK(r.lines[2].offset == 4 && r.lines[2].addr == 0x401008);
    CHECK(r.lines[3].offset == (size_t)-1); /* 无锚点 */
    CHECK(r.lines[4].offset == (size_t)-1);
    CHECK(strstr(r.code, "注入后端") != NULL);
    CHECK(strstr(r.code, "\x01") == NULL); /* 控制字符已剥离 */

    CHECK(np_dc2_render(&r, md, sizeof(md)) > 0);
    CHECK(strstr(md, "注入 AI 后端") != NULL);
    CHECK(strstr(md, "1 | 0x0 | int sub_401000(void) {") == NULL); /* 第1行无锚点 */
    CHECK(strstr(md, "2 | 0x0 | ") != NULL);
    CHECK(strstr(md, "4 | n/a") != NULL); /* 无锚点行显示为 n/a */
}

static void test_failure(void)
{
    fixture_t fx;
    np_dc2_result_t r;
    backend_state_t st;
    fixture_init(&fx);
    memset(&st, 0, sizeof(st));

    CHECK(np_dc2_generate_builtin(NULL, NP_DC2_C, "x", &r) == NP_DC2_ERR_ARG);
    CHECK(np_dc2_generate_builtin(&fx.dc, NP_DC2_C, "x", NULL) == NP_DC2_ERR_ARG);
    CHECK(np_dc2_generate_builtin(&fx.dc, (np_dc2_lang_t)99, "x", &r)
          == NP_DC2_ERR_UNSUPPORTED);
    CHECK(np_dc2_generate_external(NULL, NP_DC2_C, fake_ai, &st, "x", &r)
          == NP_DC2_ERR_ARG);
    CHECK(np_dc2_generate_external(&fx.dc, NP_DC2_C, NULL, NULL, "x", &r)
          == NP_DC2_ERR_ARG);
    CHECK(np_dc2_generate_external(&fx.dc, (np_dc2_lang_t)99, fake_ai, &st,
                                   "x", &r) == NP_DC2_ERR_UNSUPPORTED);
    CHECK(np_dc2_generate_external(&fx.dc, NP_DC2_C, fail_ai, NULL, "x", &r)
          == NP_DC2_ERR_BACKEND);
    CHECK(np_dc2_generate_external(&fx.dc, NP_DC2_C, empty_ai, NULL, "x", &r)
          == NP_DC2_ERR_BACKEND);
    {
        char buf[256];
        CHECK(np_dc2_render(NULL, buf, sizeof(buf)) == -1);
    }
}

static void test_query_sanitize(void)
{
    fixture_t fx;
    np_dc2_result_t r;
    char out[32];
    fixture_init(&fx);
    CHECK(np_dc2_generate_builtin(&fx.dc, NP_DC2_C, "sample.bin", &r)
          == NP_DC2_OK);
    CHECK(np_dc2_line_for_offset(&r, 4) == 5);
    CHECK(np_dc2_line_for_offset(&r, 8) == 9);
    CHECK(np_dc2_line_for_offset(&r, 999) == -1);
    CHECK(np_dc2_line_for_offset(NULL, 0) == -1);
    CHECK(np_dc2_offset_for_line(&r, 1) == 0);
    CHECK(np_dc2_offset_for_line(&r, 9) == 8);
    CHECK(np_dc2_offset_for_line(&r, 0) == (size_t)-1);
    CHECK(np_dc2_offset_for_line(&r, 10) == (size_t)-1);
    CHECK(np_dc2_offset_for_line(NULL, 1) == (size_t)-1);

    np_dc2_sanitize("ab\x01" "cd\x7f" "\ne\tf", out, sizeof(out));
    CHECK_STR(out, "abcd\ne\tf");
    np_dc2_sanitize("1234567890", out, 4);
    CHECK_STR(out, "123");
}

/* 只读性：生成前后 DC1 候选逐字节不变 */
static void test_readonly(void)
{
    fixture_t fx;
    np_dc2_result_t r;
    np_dc_result_t before_dc;
    np_disasm_insn_t before_ins[9];
    backend_state_t st;
    fixture_init(&fx);
    before_dc = fx.dc;
    memcpy(before_ins, fx.ins, sizeof(before_ins));

    memset(&st, 0, sizeof(st));
    CHECK(np_dc2_generate_builtin(&fx.dc, NP_DC2_RUST, "sample.bin", &r)
          == NP_DC2_OK);
    CHECK(memcmp(&before_dc, &fx.dc, sizeof(before_dc)) == 0);
    CHECK(np_dc2_generate_external(&fx.dc, NP_DC2_C, fake_ai, &st,
                                   "sample.bin", &r) == NP_DC2_OK);
    CHECK(memcmp(&before_dc, &fx.dc, sizeof(before_dc)) == 0);
    CHECK(memcmp(before_ins, fx.ins, sizeof(before_ins)) == 0);
}

int main(void)
{
    printf("=== DC2 source generation tests ===\n");
    test_names();
    test_context();
    test_builtin_langs();
    test_external();
    test_failure();
    test_query_sanitize();
    test_readonly();
    printf("g_pass=%d g_fail=%d\n", g_pass, g_fail);
    if (g_fail) { printf("DC2 TESTS FAILED\n"); return 1; }
    printf("DC2 TESTS PASSED (%d assertions)\n", g_pass);
    return 0;
}
