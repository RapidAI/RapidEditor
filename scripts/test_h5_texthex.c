/* test_h5_texthex.c — H5 文本↔Hex 联动上下文单元测试. */
#include "np_texthex.h"

#include <stdio.h>
#include <string.h>

static int g_asserts = 0;
static int g_fails = 0;
#define CHECK(cond) do { \
    g_asserts++; \
    if (!(cond)) { \
        g_fails++; \
        printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
    } \
} while (0)

/* 注入式假 AI 后端：把上下文长度编码进输出，验证回调通路。 */
static bool fake_backend(const char *context, char *out, size_t cap, void *user)
{
    const char *tag = (const char *)user;
    int n;
    (void)context;
    if (!out || cap == 0) return false;
    n = snprintf(out, cap, "%s 解释：magic/version/name", tag ? tag : "AI");
    return n > 0 && (size_t)n < cap;
}

static bool empty_backend(const char *context, char *out, size_t cap, void *user)
{
    (void)context; (void)user;
    if (out && cap) out[0] = '\0';
    return true;
}

static bool fail_backend(const char *context, char *out, size_t cap, void *user)
{
    (void)context; (void)out; (void)cap; (void)user;
    return false;
}

static void test_names(void)
{
    CHECK(strstr(np_th_dir_name(NP_TH_HEX_TO_TEXT), "Hex") != NULL);
    CHECK(strstr(np_th_dir_name(NP_TH_TEXT_TO_HEX), "定位") != NULL);
    CHECK(strcmp(np_th_task_name(NP_TH_TASK_EXPLAIN), "解释") == 0);
    CHECK(strcmp(np_th_task_name(NP_TH_TASK_TRANSLATE), "翻译") == 0);
    CHECK(strcmp(np_th_status_name(NP_TH_OK), "OK") == 0);
    CHECK(strstr(np_th_status_name(NP_TH_ERR_BACKEND), "后端") != NULL);
}

static void test_clamp(void)
{
    bool trunc;
    size_t at, n;

    /* 选区在限内：不截断 */
    n = np_th_clamp(0, 100, 1000, 256, &trunc, &at);
    CHECK(n == 100);
    CHECK(trunc == false);
    CHECK(at == SIZE_MAX);

    /* 超上限：向下对齐到 16 的倍数（100 → 96） */
    n = np_th_clamp(0, 100, 1000, 100, &trunc, &at);
    CHECK(n == 96);
    CHECK(trunc == true);
    CHECK(at == 96);

    /* cap 非 16 倍数：200 → 192 */
    n = np_th_clamp(0, 500, 1000, 200, &trunc, &at);
    CHECK(n == 192);
    CHECK(at == 192);

    /* 越文件尾：先裁到文件尾，再判上限 */
    n = np_th_clamp(950, 200, 1000, 256, &trunc, &at);
    CHECK(n == 50);
    CHECK(trunc == false);

    /* 起点越界 */
    n = np_th_clamp(2000, 10, 1000, 256, &trunc, &at);
    CHECK(n == 0);
    CHECK(trunc == true);

    /* cap_hint <= 0 用默认 4096；不足 16 的 cap 取 16 */
    n = np_th_clamp(0, 5000, 10000, 0, &trunc, &at);
    CHECK(n == 4096);
    CHECK(at == 4096);
    n = np_th_clamp(0, 100, 1000, 8, &trunc, &at);
    CHECK(n == 16);
}

static void test_extract_strings(void)
{
    uint8_t data[] = {
        0x00, 0x01, 'M','Z', 0x90,  /* 短串 MZ(2) < 3，不计 */
        'h','e','l','l','o', 0x00,  /* hello(5) */
        0xFF, 0xFE,
        'a','b','c','d','e','f','g','h',  /* abcdefgh(8) */
        0x00
    };
    size_t len = sizeof(data);
    np_th_string_t s[8];
    int n;

    n = np_th_extract_strings(data, 0, len, 3, s, 8);
    CHECK(n == 2);
    if (n >= 1) {
        CHECK(s[0].offset == 5);
        CHECK(s[0].length == 5);
        CHECK(strcmp(s[0].text, "hello") == 0);
    }
    if (n >= 2) {
        CHECK(s[1].offset == 13);
        CHECK(s[1].length == 8);
        CHECK(strcmp(s[1].text, "abcdefgh") == 0);
    }

    /* min_print=2 时 MZ 应命中 */
    n = np_th_extract_strings(data, 0, len, 2, s, 8);
    CHECK(n == 3);

    /* 上限 max=1 只取第一条 */
    n = np_th_extract_strings(data, 0, len, 3, s, 1);
    CHECK(n == 1);

    /* 无参数 */
    CHECK(np_th_extract_strings(NULL, 0, len, 3, s, 8) == 0);
    CHECK(np_th_extract_strings(data, 0, len, 3, NULL, 8) == 0);
}

static void test_hex2text_builtin(void)
{
    uint8_t data[] = {
        'P','K', 0x03, 0x04, 'F','I','L','E','N','A','M','E', 0x00, 0x00
    };
    np_th_result_t r;
    int n;

    CHECK(np_th_hex2text_builtin(data, 0, sizeof(data), sizeof(data), 0,
                                 NP_TH_TASK_EXPLAIN, "sample.zip", &r) == NP_TH_OK);
    CHECK(r.dir == NP_TH_HEX_TO_TEXT);
    CHECK(r.candidate == true);
    CHECK(r.readonly == true);
    CHECK(r.conf == 45);
    CHECK(strcmp(r.source, "sample.zip") == 0);
    CHECK(strstr(r.note, "ASCII") != NULL);

    n = np_th_extract_strings(data, 0, sizeof(data), 3, r.strings, NP_TH_MAX_STRINGS);
    CHECK(n == r.nstrings);
    CHECK(r.nstrings >= 1);
    CHECK(strstr(r.explanation, "候选") != NULL);
    CHECK(strstr(r.explanation, "@0x") != NULL);

    /* 无选区 */
    CHECK(np_th_hex2text_builtin(data, 0, 0, sizeof(data), 0,
                                 NP_TH_TASK_EXPLAIN, NULL, &r) == NP_TH_ERR_NOSEL);
    /* 参数错 */
    CHECK(np_th_hex2text_builtin(NULL, 0, 5, 5, 0,
                                 NP_TH_TASK_EXPLAIN, NULL, &r) == NP_TH_ERR_ARG);
}

static void test_hex2text_builtin_truncation(void)
{
    uint8_t data[512];
    np_th_result_t r;
    memset(data, 0, sizeof data);
    memcpy(data, "VERSION-1.0-BUILD", 17);

    /* cap=64 → 对齐 64，选区 512 → 截断 @64 */
    CHECK(np_th_hex2text_builtin(data, 0, sizeof(data), sizeof(data), 64,
                                 NP_TH_TASK_TRANSLATE, "bin", &r) == NP_TH_OK);
    CHECK(r.truncated == true);
    CHECK(r.sent_bytes == 64);
    CHECK(r.trunc_at == 64);
    CHECK(r.task == NP_TH_TASK_TRANSLATE);
    CHECK(strstr(r.explanation, "截断") != NULL);
    CHECK(strstr(r.explanation, "翻译") != NULL);
}

static void test_hex2text_external(void)
{
    uint8_t data[] = { 'H','E','A','D','E','R', 0x01, 0x02, 'T','A','I','L' };
    np_th_result_t r;

    CHECK(np_th_hex2text_external(data, 0, sizeof(data), sizeof(data), 0,
                                  NP_TH_TASK_EXPLAIN, "blob",
                                  fake_backend, (void *)"TEST", &r) == NP_TH_OK);
    CHECK(r.dir == NP_TH_HEX_TO_TEXT);
    CHECK(r.candidate == true);
    CHECK(r.readonly == true);
    CHECK(r.conf == 50);
    CHECK(strstr(r.explanation, "TEST") != NULL);
    CHECK(strstr(r.explanation, "magic/version/name") != NULL);
    CHECK(strstr(r.explanation, "候选") != NULL);

    /* 后端失败 */
    CHECK(np_th_hex2text_external(data, 0, sizeof(data), sizeof(data), 0,
                                  NP_TH_TASK_EXPLAIN, "blob",
                                  fail_backend, NULL, &r) == NP_TH_ERR_BACKEND);
    /* 后端空输出 */
    CHECK(np_th_hex2text_external(data, 0, sizeof(data), sizeof(data), 0,
                                  NP_TH_TASK_EXPLAIN, "blob",
                                  empty_backend, NULL, &r) == NP_TH_ERR_BACKEND);
}

static void test_sanitize(void)
{
    char out[64];
    char in[] = { 'A', 0x01, 'B', 0x7f, 'C', '\n', 'D', 0 };
    np_th_sanitize(in, out, sizeof out);
    CHECK(strcmp(out, "ABC\nD") == 0);  /* \x01 与 DEL 被剥离，\n 保留 */
    np_th_sanitize(NULL, out, sizeof out);
    CHECK(out[0] == '\0');
}

static void test_text2hex(void)
{
    uint8_t data[] = {
        'a','b','c', 0x00, 'a','b','c', 0xFF, 'a','b','c', 0x00
    };
    np_th_result_t r;

    CHECK(np_th_text2hex(data, sizeof(data), (const uint8_t *)"abc", 3, 0,
                         "sel", &r) == NP_TH_OK);
    CHECK(r.dir == NP_TH_TEXT_TO_HEX);
    CHECK(r.candidate == true);
    CHECK(r.readonly == true);
    CHECK(r.conf == 60);
    CHECK(r.nhits == 3);
    CHECK(r.hits[0].offset == 0);
    CHECK(r.hits[1].offset == 4);
    CHECK(r.hits[2].offset == 8);
    CHECK(r.hits[0].length == 3);
    CHECK(strstr(r.note, "UTF-8") != NULL);

    /* 未命中 */
    CHECK(np_th_text2hex(data, sizeof(data), (const uint8_t *)"XYZ", 3, 0,
                         "sel", &r) == NP_TH_ERR_NOSEL);
    CHECK(r.nhits == 0);

    /* 参数错 */
    CHECK(np_th_text2hex(NULL, 4, (const uint8_t *)"a", 1, 0, "x", &r) == NP_TH_ERR_ARG);
    CHECK(np_th_text2hex(data, 4, NULL, 1, 0, "x", &r) == NP_TH_ERR_ARG);
    CHECK(np_th_text2hex(data, 4, (const uint8_t *)"a", 0, 0, "x", &r) == NP_TH_ERR_ARG);
}

static void test_text2hex_truncation(void)
{
    uint8_t data[600];
    uint8_t needle[300];
    np_th_result_t r;
    memset(data, 'x', sizeof data);
    memset(needle, 'x', sizeof needle);

    /* needle 300 → 截断到 288（16 倍数）；data 600 应有多处命中 */
    CHECK(np_th_text2hex(data, sizeof(data), needle, sizeof(needle), 300,
                         "big", &r) == NP_TH_OK);
    CHECK(r.truncated == true);
    CHECK(r.sent_bytes == 288);
    CHECK(r.trunc_at == 288);
    CHECK(r.nhits >= 1);
}

static void test_build_context(void)
{
    uint8_t data[] = { 'H','e','l','l','o', 0, 'W','o','r','l','d' };
    np_th_string_t s[4];
    char ctx[NP_TH_MAX_CTX];
    int n, ns;

    ns = np_th_extract_strings(data, 0, sizeof(data), 3, s, 4);
    CHECK(ns == 2);
    n = np_th_build_context_hex2text(data, 0, sizeof(data), s, ns,
                                     true, 0x40, NP_TH_TASK_TRANSLATE,
                                     "src", ctx, sizeof ctx);
    CHECK(n > 0);
    CHECK(strstr(ctx, "翻译") != NULL);
    CHECK(strstr(ctx, "0x40") != NULL);
    CHECK(strstr(ctx, "截断") != NULL);
    CHECK(strstr(ctx, "Hello") != NULL);
    CHECK(strstr(ctx, "World") != NULL);
    CHECK(strstr(ctx, "48 65 6C 6C 6F") != NULL);

    CHECK(np_th_build_context_hex2text(NULL, 0, 4, s, ns, false, 0,
                                       NP_TH_TASK_EXPLAIN, "x", ctx, sizeof ctx) == -1);
}

static void test_render(void)
{
    uint8_t data[] = { 'T','E','S','T', 0x00, 'O','K','!' };
    np_th_result_t r;
    char md[NP_TH_MAX_CTX];
    int n;

    CHECK(np_th_hex2text_builtin(data, 0, sizeof(data), sizeof(data), 0,
                                 NP_TH_TASK_EXPLAIN, "f", &r) == NP_TH_OK);
    n = np_th_render(&r, md, sizeof md);
    CHECK(n > 0);
    CHECK(strstr(md, "H5 文本↔Hex 联动报告") != NULL);
    CHECK(strstr(md, "候选·待确认") != NULL);
    CHECK(strstr(md, "可打印串") != NULL);

    CHECK(np_th_text2hex(data, sizeof(data), (const uint8_t *)"TEST", 4, 0,
                         "f", &r) == NP_TH_OK);
    n = np_th_render(&r, md, sizeof md);
    CHECK(n > 0);
    CHECK(strstr(md, "定位命中") != NULL);
    CHECK(strstr(md, "0x0") != NULL);

    CHECK(np_th_render(&r, NULL, 0) == -1);
}

int main(void)
{
    test_names();
    test_clamp();
    test_extract_strings();
    test_hex2text_builtin();
    test_hex2text_builtin_truncation();
    test_hex2text_external();
    test_sanitize();
    test_text2hex();
    test_text2hex_truncation();
    test_build_context();
    test_render();

    printf("test_h5_texthex: %d assertions, %d failures\n", g_asserts, g_fails);
    return g_fails == 0 ? 0 : 1;
}
