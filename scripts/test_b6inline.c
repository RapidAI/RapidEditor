/* test_b6inline.c — B6 补全升级单元测试（C99 / 无 UI）.
 * 与 vendor CUI 的 cui__ed_ghost_seg 同语义解析（vendor 侧为 static，
 * 由 UI 集成验证；此处验证模型层纯函数）。 */
#include "np_b6.h"
#include <stdio.h>
#include <string.h>

static int checks = 0, failures = 0;
#define CHECK(c) do { checks++; if (!(c)) { \
    printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

static char g_buf[NP_B6_MAX_PREVIEW];

/* ---------- 段统计 ---------- */
static void test_segments(void)
{
    CHECK(np_b6_segment_count(NULL) == 0);
    CHECK(np_b6_segment_count("") == 0);
    CHECK(np_b6_segment_count("hello") == 1);
    CHECK(np_b6_segment_count("a\nb") == 2);
    CHECK(np_b6_segment_count("a\nb\nc") == 3);
    CHECK(np_b6_segment_count("a\n") == 2);      /* 尾换行：末空段 */
    CHECK(np_b6_segment_count("\n") == 2);
    CHECK(np_b6_segment_count("a\r\nb") == 2);
}

/* ---------- 下一段预览 ---------- */
static void test_preview(void)
{
    CHECK(np_b6_next_preview(NULL, g_buf, sizeof g_buf) == -1);
    CHECK(np_b6_next_preview("", g_buf, sizeof g_buf) == -1);
    CHECK(np_b6_next_preview("int x = 0;", g_buf, sizeof g_buf) == 10);
    CHECK(strcmp(g_buf, "int x = 0;") == 0);
    CHECK(np_b6_next_preview("line1\nline2", g_buf, sizeof g_buf) == 5);
    CHECK(strcmp(g_buf, "line1") == 0);
    /* tabstop 剥离 */
    CHECK(np_b6_next_preview("int ${1:name} = ${2};\nnext", g_buf, sizeof g_buf) == 12);
    CHECK(strcmp(g_buf, "int name = ;") == 0);
    CHECK(np_b6_next_preview("call(${3:arg})", g_buf, sizeof g_buf) == 9);
    CHECK(strcmp(g_buf, "call(arg)") == 0);
    /* 只测长度（out=NULL）不崩 */
    CHECK(np_b6_next_preview("abc", NULL, 0) == 3);
    /* cap 截断安全 */
    CHECK(np_b6_next_preview("averylongsegmentwithouttabs", g_buf, 8) > 0);
    CHECK(strlen(g_buf) <= 7);
}

/* ---------- 剩余段数 ---------- */
static void test_remaining(void)
{
    CHECK(np_b6_remaining(NULL) == 0);
    CHECK(np_b6_remaining("only") == 0);
    CHECK(np_b6_remaining("a\nb") == 1);
    CHECK(np_b6_remaining("a\nb\nc") == 2);
    CHECK(np_b6_remaining("a\n") == 1);
}

/* ---------- tabstop 识别与剥离 ---------- */
static void test_tabstop(void)
{
    CHECK(np_b6_has_tabstop("x ${1:foo} y") == true);
    CHECK(np_b6_has_tabstop("x ${2} y") == true);
    CHECK(np_b6_has_tabstop("x $2 y") == false);           /* 裸 $n 不是标记 */
    CHECK(np_b6_has_tabstop("price $5 and $10") == false);  /* 正文价格不误吞 */
    CHECK(np_b6_has_tabstop("plain text") == false);
    CHECK(np_b6_has_tabstop(NULL) == false);

    CHECK(np_b6_strip_tabstop("a${1:foo}b", g_buf, sizeof g_buf) == 5);
    CHECK(strcmp(g_buf, "afoob") == 0);
    CHECK(np_b6_strip_tabstop("a$2b", g_buf, sizeof g_buf) == 4);
    CHECK(strcmp(g_buf, "a$2b") == 0);
    CHECK(np_b6_strip_tabstop("x${3}y", g_buf, sizeof g_buf) == 2);
    CHECK(strcmp(g_buf, "xy") == 0);
    CHECK(np_b6_strip_tabstop("no stops", g_buf, sizeof g_buf) == 8);
    CHECK(strcmp(g_buf, "no stops") == 0);
    /* 只在段内剥离（\n 处停） */
    CHECK(np_b6_strip_tabstop("l1 ${1:x}\nl2 ${2}", g_buf, sizeof g_buf) == 4);
    CHECK(strcmp(g_buf, "l1 x") == 0);
    /* 未闭合 ${1:abc → 原样保留（fail-safe） */
    CHECK(np_b6_strip_tabstop("bad ${1:abc", g_buf, sizeof g_buf) == 11);
    CHECK(strcmp(g_buf, "bad ${1:abc") == 0);
    CHECK(np_b6_strip_tabstop("abc", NULL, 0) == 3);
}

/* ---------- 来源指示 ---------- */
static void test_source(void)
{
    np_b6_source_t src;
    memset(&src, 0, sizeof src);
    src.ai_used = true;
    CHECK(np_b6_source_line(&src, g_buf, sizeof g_buf) > 0);
    CHECK(strstr(g_buf, "候选") != NULL);
    CHECK(strstr(g_buf, "未知") != NULL);   /* 空字段占位 */
    snprintf(src.backend, sizeof src.backend, "my-provider");
    snprintf(src.model, sizeof src.model, "gpt-x");
    CHECK(np_b6_source_line(&src, g_buf, sizeof g_buf) > 0);
    CHECK(strstr(g_buf, "my-provider") != NULL);
    CHECK(strstr(g_buf, "gpt-x") != NULL);
    CHECK(strstr(g_buf, "AI 生成") != NULL);
    src.ai_used = false;
    CHECK(np_b6_source_line(&src, g_buf, sizeof g_buf) > 0);
    CHECK(strstr(g_buf, "本地补全") != NULL);
    CHECK(np_b6_source_line(NULL, g_buf, sizeof g_buf) > 0);
    CHECK(strstr(g_buf, "来源未提供") != NULL);
    CHECK(np_b6_source_line(&src, NULL, 0) == 0);
}

/* ---------- 失败退避 ---------- */
static void test_backoff(void)
{
    CHECK(np_b6_backoff_delay(1, 0) == 1);
    CHECK(np_b6_backoff_delay(2, 2) == 2);      /* streak<3 原值 */
    CHECK(np_b6_backoff_delay(2, 3) == 4);      /* ×2 */
    CHECK(np_b6_backoff_delay(2, 4) == 8);      /* ×4 */
    CHECK(np_b6_backoff_delay(2, 5) == 16);     /* ×8 */
    CHECK(np_b6_backoff_delay(2, 99) == 16);    /* 封顶 8× */
    CHECK(np_b6_backoff_delay(0, 0) == 1);      /* 下限 */
    CHECK(np_b6_backoff_delay(-5, 9) >= 1);
}

int main(void)
{
    test_segments();
    test_preview();
    test_remaining();
    test_tabstop();
    test_source();
    test_backoff();
    printf("B6 inline: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
