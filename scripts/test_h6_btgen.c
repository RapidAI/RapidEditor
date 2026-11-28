/* test_h6_btgen.c — H6 二进制模板生成单元测试（MSVC /W4 零警告） */
#include "np_btgen.h"

#include <stdio.h>
#include <string.h>

static int g_assertions = 0;
#define CHECK(x) do { g_assertions++; if (!(x)) { \
    fprintf(stderr, "FAIL L%d: %s\n", __LINE__, #x); return; } } while (0)

static void scpy_stub(char *dst, size_t cap, const char *src)
{
    size_t i = 0;
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    while (i + 1 < cap && src[i]) { dst[i] = src[i]; i++; }
    dst[i] = '\0';
}

typedef struct {
    int  calls;
    char ctx[NP_BG_MAX_CTX];
    bool valid;     /* 输出是否合法模板 */
} ai_state_t;

/* 合法 AI 后端输出 */
static bool fake_ai(const char *context, char *out, size_t cap, void *user)
{
    ai_state_t *st = (ai_state_t *)user;
    st->calls++;
    scpy_stub(st->ctx, sizeof(st->ctx), context);
    if (st->valid)
        scpy_stub(out, cap,
                  "LittleEndian();\nstruct Hdr {\n  char magic[4];\n  uint32 size;\n};\nHdr h;\n");
    else
        scpy_stub(out, cap, "this is not valid DSL {{{\n");
    return true;
}

static bool empty_ai(const char *context, char *out, size_t cap, void *user)
{
    (void)context; (void)user;
    if (cap > 0) out[0] = '\0';
    return true;
}

/* ---------- 内置启发式 ---------- */
static void test_builtin(void)
{
    unsigned char d[32];
    np_bg_result_t r;
    np_bg_status_t s;
    memset(d, 0, sizeof(d));
    memcpy(d, "\x89PNG\r\n\x1a\n", 8);
    memcpy(d + 8, "IHDR", 4);
    d[12] = 0; d[13] = 0; d[14] = 0; d[15] = 13;

    s = np_bg_generate_builtin(d, 32, "probe.bin", 32, &r);
    CHECK(s == NP_BG_OK);
    CHECK(r.source == NP_BG_BUILTIN);
    CHECK(r.candidate == true);
    CHECK(r.readonly == true);
    CHECK(r.conf == 45);
    CHECK(r.ninferred > 0);
    CHECK(strcmp(r.source_name, "probe.bin") == 0);
    CHECK(strstr(r.template, "候选·待确认") != NULL);
    CHECK(strstr(r.template, "probe.bin") != NULL);
    CHECK(strstr(r.template, "uint32") != NULL);
    CHECK(strstr(r.template, "char str_") != NULL);
    CHECK(strstr(r.template, "ubyte pad_") != NULL);
    CHECK(r.note[0] != '\0');
    /* 生成的模板必须通过 np_bt 语法门禁 */
    CHECK(np_bt_validate(r.template, NULL, 0) == true);
}

/* ---------- 端序推断 ---------- */
static void test_endian(void)
{
    unsigned char le[32], be[32], unk[32];
    np_bg_result_t r;
    memset(le, 0, sizeof(le)); memset(be, 0, sizeof(be)); memset(unk, 0, sizeof(unk));
    /* 小端：小整数低字节在前、高字节为 0 */
    le[0] = 1; le[4] = 2; le[8] = 3; le[12] = 4;
    CHECK(np_bg_generate_builtin(le, 32, "le", 32, &r) == NP_BG_OK);
    CHECK(r.endian == NP_BG_LITTLE);
    CHECK(strstr(r.template, "LittleEndian();") != NULL);
    /* 大端：小整数高字节在前、低字节为 0 */
    be[3] = 1; be[7] = 2; be[11] = 3; be[15] = 4;
    CHECK(np_bg_generate_builtin(be, 32, "be", 32, &r) == NP_BG_OK);
    CHECK(r.endian == NP_BG_BIG);
    CHECK(strstr(r.template, "BigEndian();") != NULL);
    /* 全零/无规律 → 未知，不臆造端序声明 */
    CHECK(np_bg_generate_builtin(unk, 32, "unk", 4, &r) == NP_BG_OK);
    CHECK(r.endian == NP_BG_UNKNOWN);
}

/* ---------- max_fields 限制 ---------- */
static void test_field_limit(void)
{
    unsigned char d[64];
    np_bg_result_t r;
    memset(d, 0, sizeof(d));
    for (int i = 0; i < 64; i++) d[i] = (unsigned char)(i + 1);
    CHECK(np_bg_generate_builtin(d, 64, "f", 4, &r) == NP_BG_OK);
    CHECK(r.ninferred == 4);
    CHECK(strstr(r.note, "max_fields") != NULL);
    CHECK(np_bt_validate(r.template, NULL, 0) == true);
}

/* ---------- 上下文包 ---------- */
static void test_context(void)
{
    unsigned char d[20];
    char ctx[NP_BG_MAX_CTX];
    int n;
    memset(d, 0x41, sizeof(d));
    n = np_bg_build_context(d, sizeof(d), "a header then data", "x.bin",
                            ctx, sizeof ctx);
    CHECK(n > 0);
    CHECK(strstr(ctx, "010 Editor") != NULL);
    CHECK(strstr(ctx, "a header then data") != NULL);
    CHECK(strstr(ctx, "x.bin") != NULL);
    CHECK(strstr(ctx, "20 字节") != NULL);
    CHECK(strstr(ctx, "41 41 41 41") != NULL);
    CHECK(strstr(ctx, "候选·待确认") != NULL);
    CHECK(np_bg_build_context(NULL, 4, NULL, NULL, ctx, sizeof ctx) == -1);
    CHECK(np_bg_build_context(d, 4, NULL, NULL, NULL, sizeof ctx) == -1);
}

/* ---------- 注入 AI 后端 ---------- */
static void test_external(void)
{
    unsigned char d[16];
    np_bg_result_t r;
    ai_state_t st;
    memset(d, 0x41, sizeof(d));
    memset(&st, 0, sizeof(st));
    st.valid = true;

    CHECK(np_bg_generate_external(d, 16, "a 4-byte magic + size", "x.bin",
                                  fake_ai, &st, &r) == NP_BG_OK);
    CHECK(st.calls == 1);
    CHECK(strstr(st.ctx, "a 4-byte magic + size") != NULL);
    CHECK(strstr(st.ctx, "41 41 41 41") != NULL);
    CHECK(r.source == NP_BG_EXTERNAL);
    CHECK(r.candidate == true);
    CHECK(r.readonly == true);
    CHECK(strstr(r.template, "struct Hdr") != NULL);
    CHECK(strstr(r.template, "候选·待确认") != NULL);
    CHECK(np_bt_validate(r.template, NULL, 0) == true);
}

/* ---------- 失败路径 ---------- */
static void test_failure(void)
{
    unsigned char d[8];
    np_bg_result_t r;
    ai_state_t st;
    memset(d, 0x41, sizeof(d));
    memset(&st, 0, sizeof(st));
    st.valid = true;

    CHECK(np_bg_generate_builtin(NULL, 8, "x", 8, &r) == NP_BG_ERR_ARG);
    CHECK(np_bg_generate_builtin(d, 0, "x", 8, &r) == NP_BG_ERR_ARG);
    CHECK(np_bg_generate_builtin(d, 8, "x", 0, &r) == NP_BG_ERR_ARG);
    CHECK(np_bg_generate_external(d, 0, NULL, NULL, fake_ai, &st, &r) == NP_BG_ERR_ARG);
    CHECK(np_bg_generate_external(d, 8, NULL, NULL, NULL, &st, &r) == NP_BG_ERR_ARG);
    CHECK(np_bg_generate_external(d, 8, NULL, NULL, empty_ai, &st, &r)
          == NP_BG_ERR_BACKEND);

    st.valid = false;
    CHECK(np_bg_generate_external(d, 8, NULL, NULL, fake_ai, &st, &r)
          == NP_BG_ERR_SYNTAX);

    CHECK(strcmp(np_bg_status_name(NP_BG_ERR_SYNTAX), "模板语法不合法") == 0);
    CHECK(strcmp(np_bg_source_name(NP_BG_EXTERNAL), "AI 后端") == 0);
    CHECK(strcmp(np_bg_endian_name(NP_BG_BIG), "大端") == 0);
}

/* ---------- 清洗 ---------- */
static void test_sanitize(void)
{
    char out[64];
    np_bg_sanitize("ab\x01" "cd\x7f" "\ne\tf", out, sizeof out);
    CHECK(strcmp(out, "abcd\ne\tf") == 0);
    np_bg_sanitize(NULL, out, sizeof out);
    CHECK(out[0] == '\0');
}

/* ---------- 结构树解析 ---------- */
static void test_tree(void)
{
    unsigned char d[16];
    np_bg_result_t r;
    np_bt_result tree;
    memset(d, 0, sizeof(d));
    memcpy(d, "ABCD", 4);
    d[4] = 8; d[5] = 0; d[6] = 0; d[7] = 0;
    CHECK(np_bg_generate_builtin(d, 16, "tree", 8, &r) == NP_BG_OK);
    CHECK(np_bg_parse_tree(r.template, d, 16, &tree) == true);
    CHECK(tree.count > 0);
    CHECK(tree.fields[0].offset == 0);
    np_bt_result_free(&tree);
    CHECK(np_bg_parse_tree(NULL, d, 16, &tree) == false);
}

/* ---------- 渲染 ---------- */
static void test_render(void)
{
    unsigned char d[8];
    np_bg_result_t r;
    char md[NP_BG_MAX_RENDER];
    memset(d, 0x41, sizeof(d));
    CHECK(np_bg_generate_builtin(d, 8, "r.bin", 8, &r) == NP_BG_OK);
    CHECK(np_bg_render(&r, md, sizeof md) > 0);
    CHECK(strstr(md, "H6 二进制模板生成报告") != NULL);
    CHECK(strstr(md, "r.bin") != NULL);
    CHECK(strstr(md, "内置启发式") != NULL);
    CHECK(strstr(md, "候选·待确认") != NULL);
    CHECK(strstr(md, "模板 DSL") != NULL);
    CHECK(np_bg_render(NULL, md, sizeof md) == -1);
    CHECK(np_bg_render(&r, NULL, sizeof md) == -1);
}

int main(void)
{
    test_builtin();
    test_endian();
    test_field_limit();
    test_context();
    test_external();
    test_failure();
    test_sanitize();
    test_tree();
    test_render();
    printf("H6 btgen: %d assertions passed\n", g_assertions);
    return 0;
}
