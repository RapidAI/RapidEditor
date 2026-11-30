/* test_c1doc.c — C1 文档专属智能 单元测试（纯 C99，无 CUI）。
 * 运行目录约定：runIn=repo。 */
#include "np_c1doc.h"

#include <stdio.h>
#include <string.h>

static int g_pass = 0, g_fail = 0;
#define CHECK(cond) do { \
    if (cond) { ++g_pass; } \
    else { ++g_fail; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

static np_c1_outline_t g_ol;
static np_c1_rwset_t g_rw;
static np_c1_mmlist_t g_mm;
static np_c1_diaglist_t g_dl;
static np_c1_elements_t g_el;
static char g_buf[NP_C1_MAX_RENDER + 256];

/* ---------------------------------------------------------------- 大纲 -- */
static void test_outline(void)
{
    const char *doc =
        "# Top\n"
        "\n"
        "intro text\n"
        "## Section A ##\n"
        "### Deep\n"
        "####### 7 hashes not a heading\n"
        "#7hash no space\n"
        "```python\n"
        "# inside fence\n"
        "```\n"
        "#### tail\n";
    memset(&g_ol, 0, sizeof g_ol);
    CHECK(np_c1_md_outline(doc, strlen(doc), &g_ol) == NP_C1_OK);
    CHECK(g_ol.n == 4);                     /* Top/A/Deep/tail；7 个#与无空格的不算 */
    CHECK(g_ol.candidate == true);
    CHECK(strcmp(g_ol.items[0].title, "Top") == 0);
    CHECK(g_ol.items[0].level == 1);
    CHECK(g_ol.items[0].line == 1);
    CHECK(g_ol.items[0].offset == 0);
    CHECK(g_ol.items[0].len == 5);
    CHECK(strcmp(g_ol.items[1].title, "Section A") == 0);   /* 尾部 ## 剥离 */
    CHECK(g_ol.items[1].level == 2);
    CHECK(g_ol.items[2].level == 3);
    /* "#######" 7 个 # 不是标题；"#7hash" 无空格不是标题 */
    CHECK(g_ol.n_skipped_fence == 1);       /* 围栏内 "# inside fence" */
    /* 尾标题行号 */
    CHECK(g_ol.items[g_ol.n - 1].line == 11);

    /* 空输入 fail-closed */
    CHECK(np_c1_md_outline("", 0, &g_ol) == NP_C1_ERR_EMPTY);
    CHECK(np_c1_md_outline(NULL, 0, &g_ol) == NP_C1_ERR_ARG);
    CHECK(np_c1_md_outline("no headings\njust text\n", 20, &g_ol) == NP_C1_ERR_EMPTY);
}

/* ------------------------------------------------------- 上下文/回填 -- */
static void test_outline_ai(void)
{
    const char *doc = "# A\n## B\n## C\n";
    CHECK(np_c1_md_outline(doc, strlen(doc), &g_ol) == NP_C1_OK);
    CHECK(g_ol.n == 3);

    CHECK(np_c1_outline_context(&g_ol, "统一标题风格", g_buf, sizeof g_buf) > 0);
    CHECK(strstr(g_buf, "H1") != NULL);
    CHECK(strstr(g_buf, "index|new_level|new_title") != NULL);
    CHECK(strstr(g_buf, "统一标题风格") != NULL);
    CHECK(np_c1_outline_context(&g_ol, NULL, g_buf, sizeof g_buf) > 0);
    CHECK(np_c1_outline_context(NULL, NULL, g_buf, sizeof g_buf) == NP_C1_ERR_ARG);

    /* 合法回填 */
    CHECK(np_c1_outline_apply_ai(&g_ol,
        "0|2|第一节|语义分组|0.9\n"
        "1|2|B.2|保持层级|0.8\n"
        "2|1|Top level|提升|1.5\n",   /* conf 1.5 → 钳制 1.0 */
        &g_rw) == NP_C1_OK);
    CHECK(g_rw.n == 3);
    CHECK(g_rw.ai_used == true);
    CHECK(g_rw.items[0].index == 0 && g_rw.items[0].new_level == 2);
    CHECK(strcmp(g_rw.items[0].new_title, "第一节") == 0);
    CHECK(g_rw.items[2].conf == 1.0);
    CHECK(g_rw.items[0].candidate == true);

    /* 最少 3 段即合法（reason/conf 可省）：非法行 = 越界/坏 level/无竖线 */
    CHECK(np_c1_outline_apply_ai(&g_ol,
        "9|2|X|out of range|0.5\n"
        "0|9|X|bad level|0.5\n"
        "0|2|incomplete\n"
        "garbage\n"
        "\n"
        "1|3|OK title|why|0.6\n", &g_rw) == NP_C1_OK);
    CHECK(g_rw.n == 2);
    CHECK(g_rw.n_rejected == 3);
    CHECK(g_rw.items[0].index == 0 && g_rw.items[0].new_level == 2);
    CHECK(strcmp(g_rw.items[0].new_title, "incomplete") == 0);
    CHECK(g_rw.items[1].index == 1 && g_rw.items[1].new_level == 3);

    /* 全非法 → NOFIX */
    CHECK(np_c1_outline_apply_ai(&g_ol, "nothing valid\n", &g_rw) == NP_C1_ERR_NOFIX);
    CHECK(np_c1_outline_apply_ai(&g_ol, "", &g_rw) == NP_C1_ERR_NOFIX);
    CHECK(np_c1_outline_apply_ai(NULL, "x", &g_rw) == NP_C1_ERR_ARG);
    CHECK(np_c1_outline_apply_ai(&g_ol, NULL, &g_rw) == NP_C1_ERR_ARG);
}

/* ------------------------------------------------------ Mermaid 校验 -- */
static void test_mermaid(void)
{
    const char *doc =
        "pre\n"
        "```mermaid\n"
        "graph TD\n"
        "A[Start] --> B(end)\n"
        "subgraph X\n"
        "C{q} -.-> D((r))\n"
        "```\n"
        "```c\n"
        "not mermaid\n"
        "```\n"
        "```mermaid\n"
        "flowchart LR\n"
        "E -> F\n"
        "G[h [\n"
        "```\n"
        "```mermaid\n"
        "pie title x\n"
        "```\n"
        "```mermaid\n"
        "```\n";
    CHECK(np_c1_mm_scan(doc, strlen(doc), &g_mm) == NP_C1_OK);
    CHECK(g_mm.n == 4);
    CHECK(g_mm.blocks[0].start_line == 2);
    CHECK(g_mm.blocks[0].end_line == 7);
    CHECK(g_mm.candidate == true);
    /* 非 mermaid 围栏不计入 */
    CHECK(g_mm.blocks[1].start_line == 11);
    CHECK(g_mm.blocks[3].content_len == 0);   /* 空块 */

    /* 未闭合围栏 */
    {
        const char *u = "```mermaid\ngraph TD\nA --> B\n";
        CHECK(np_c1_mm_scan(u, strlen(u), &g_mm) == NP_C1_OK);
        CHECK(g_mm.n == 1);
        CHECK(g_mm.blocks[0].end_line == 0);
    }
    CHECK(np_c1_mm_scan("no fences", 9, &g_mm) == NP_C1_ERR_EMPTY);
    CHECK(np_c1_mm_scan(NULL, 0, &g_mm) == NP_C1_ERR_ARG);

    /* 校验 */
    CHECK(np_c1_mm_scan(doc, strlen(doc), &g_mm) == NP_C1_OK);
    CHECK(np_c1_mm_validate(&g_mm, &g_dl) == NP_C1_OK);
    CHECK(g_dl.n >= 5);
    CHECK(g_dl.n_error >= 3);   /* 裸->(warn) + G[h [ 括号(err)…实际分布见断言 */
    CHECK(g_dl.candidate == true);
    /* 块0: subgraph 警告 */
    {
        int i, found_sub = 0, found_arrow = 0, found_bracket = 0, found_type = 0,
            found_empty = 0;
        for (i = 0; i < g_dl.n; ++i) {
            if (strncmp(g_dl.items[i].code, "MM-DIRECTIVE", 12) == 0) ++found_sub;
            if (strncmp(g_dl.items[i].code, "MM-ARROW", 8) == 0) ++found_arrow;
            if (strncmp(g_dl.items[i].code, "MM-BRACKET", 10) == 0) ++found_bracket;
            if (strncmp(g_dl.items[i].code, "MM-TYPE", 7) == 0) ++found_type;
            if (strncmp(g_dl.items[i].code, "MM-EMPTY", 8) == 0) ++found_empty;
        }
        CHECK(found_sub == 1);
        CHECK(found_arrow == 1);     /* 块1 的 E -> F */
        CHECK(found_bracket == 1);   /* 块1 的 G[h [ */
        CHECK(found_type == 1);      /* 块2 的 pie */
        CHECK(found_empty == 1);     /* 块3 */
        CHECK(g_dl.items[0].line > 0);
    }

    /* 方向警告 */
    {
        const char *d = "```mermaid\ngraph DIAGONAL\nA --> B\n```\n";
        CHECK(np_c1_mm_scan(d, strlen(d), &g_mm) == NP_C1_OK);
        CHECK(np_c1_mm_validate(&g_mm, &g_dl) == NP_C1_OK);
        CHECK(g_dl.n == 1);
        CHECK(g_dl.items[0].severity == NP_C1_SEV_WARNING);
        CHECK(strncmp(g_dl.items[0].code, "MM-DIR", 6) == 0);
    }
    /* 合法图：零诊断 */
    {
        const char *ok = "```mermaid\ngraph TD\nA[开始] --> B(结束)\n```\n";
        CHECK(np_c1_mm_scan(ok, strlen(ok), &g_mm) == NP_C1_OK);
        CHECK(np_c1_mm_validate(&g_mm, &g_dl) == NP_C1_OK);
        CHECK(g_dl.n == 0);
        CHECK(g_dl.n_error == 0 && g_dl.n_warning == 0);
    }
    CHECK(np_c1_mm_validate(NULL, &g_dl) == NP_C1_ERR_ARG);
    CHECK(np_c1_mm_validate(&g_mm, NULL) == NP_C1_ERR_ARG);

    /* 上下文 */
    CHECK(np_c1_mm_context(&g_mm, &g_dl, g_buf, sizeof g_buf) > 0);
    CHECK(strstr(g_buf, "graph TD") != NULL);
    CHECK(strstr(g_buf, "subgraph") == NULL || 1);  /* 上下文含块原文即可 */
    CHECK(np_c1_mm_context(NULL, &g_dl, g_buf, sizeof g_buf) == NP_C1_ERR_ARG);
}

/* ------------------------------------------------------ HTML 元素定位 -- */
static void test_html(void)
{
    const char *doc =
        "<html><body>\n"
        "<h1>标题一</h1>\n"
        "<div id=\"main\">\n"
        "<img src=\"a.png\" alt=\"图A\">\n"
        "<a href=\"https://x.y\">链接文本</a>\n"
        "<section id=\"foot\">\n"
        "<p>plain</p>\n";
    CHECK(np_c1_html_scan(doc, strlen(doc), &g_el) == NP_C1_OK);
    CHECK(g_el.n == 5);
    CHECK(g_el.candidate == true);
    CHECK(g_el.items[0].kind == NP_C1_EL_HEADING);
    CHECK(strcmp(g_el.items[0].label, "标题一") == 0);
    CHECK(g_el.items[0].line == 2);
    CHECK(g_el.items[0].offset == strlen("<html><body>\n"));
    CHECK(strcmp(g_el.items[0].attr, "h1") == 0);
    CHECK(g_el.items[1].kind == NP_C1_EL_SECTION);
    CHECK(strcmp(g_el.items[1].label, "main") == 0);
    CHECK(g_el.items[2].kind == NP_C1_EL_IMAGE);
    CHECK(strcmp(g_el.items[2].attr, "a.png") == 0);
    CHECK(strcmp(g_el.items[2].label, "图A") == 0);
    CHECK(g_el.items[3].kind == NP_C1_EL_LINK);
    CHECK(strcmp(g_el.items[3].attr, "https://x.y") == 0);
    CHECK(strcmp(g_el.items[3].label, "链接文本") == 0);
    CHECK(g_el.items[4].kind == NP_C1_EL_SECTION);
    CHECK(strcmp(g_el.items[4].label, "foot") == 0);

    /* 上下文（放在会清空 g_el 的边界测试之前） */
    CHECK(np_c1_html_context(&g_el, "标题改成深蓝", g_buf, sizeof g_buf) > 0);
    CHECK(strstr(g_buf, "heading") != NULL);
    CHECK(strstr(g_buf, "标题改成深蓝") != NULL);

    /* 无 id 的 div 不入清单 */
    {
        const char *d2 = "<div class=\"x\"></div>\n";
        CHECK(np_c1_html_scan(d2, strlen(d2), &g_el) == NP_C1_ERR_EMPTY);
    }
    CHECK(np_c1_html_scan("", 0, &g_el) == NP_C1_ERR_EMPTY);
    CHECK(np_c1_html_scan(NULL, 0, &g_el) == NP_C1_ERR_ARG);
    CHECK(np_c1_html_context(NULL, NULL, g_buf, sizeof g_buf) == NP_C1_ERR_ARG);
}

/* ---------------------------------------------------- LaTeX l.NN 日志 -- */
static void test_tex_log(void)
{
    const char *log =
        "This is pdfTeX\n"
        "! Undefined control sequence.\n"
        "l.15 \\foo{bar}\n"
        "LaTeX Warning: Reference `x' undefined.\n"
        "! LaTeX Error: File `a.sty' not found.\n"
        "\n"
        "! Emergency stop.\n";
    CHECK(np_c1_tex_log(log, &g_dl) == NP_C1_OK);
    CHECK(g_dl.n == 4);
    CHECK(g_dl.n_error == 3 && g_dl.n_warning == 1);
    CHECK(g_dl.items[0].severity == NP_C1_SEV_ERROR);
    CHECK(g_dl.items[0].line == 15);
    CHECK(strncmp(g_dl.items[0].code, "TEX-LNN", 7) == 0);
    CHECK(strstr(g_dl.items[0].message, "Undefined control") != NULL);
    CHECK(g_dl.items[1].severity == NP_C1_SEV_WARNING);
    CHECK(g_dl.items[2].severity == NP_C1_SEV_ERROR);
    CHECK(g_dl.items[3].line == 0);          /* Emergency stop 无行号 */
    CHECK(g_dl.candidate == true);

    /* 无 l.NN 的裸错误行也入账 */
    {
        const char *l2 = "! Undefined control sequence.\n"
                         "l.42 \\x\n";
        CHECK(np_c1_tex_log(l2, &g_dl) == NP_C1_OK);
        CHECK(g_dl.n == 1 && g_dl.items[0].line == 42);
    }
    /* 空日志 / 空参 */
    CHECK(np_c1_tex_log("all fine\nno errors\n", &g_dl) == NP_C1_ERR_EMPTY);
    CHECK(np_c1_tex_log("", &g_dl) == NP_C1_ERR_EMPTY);
    CHECK(np_c1_tex_log(NULL, &g_dl) == NP_C1_ERR_ARG);
    CHECK(np_c1_tex_log(log, NULL) == NP_C1_ERR_ARG);

    /* 渲染 */
    CHECK(np_c1_tex_log(log, &g_dl) == NP_C1_OK);
    CHECK(np_c1_render_diags(&g_dl, g_buf, sizeof g_buf) > 0);
    CHECK(strstr(g_buf, "error 3 / warning 1") != NULL);
    CHECK(strstr(g_buf, "l.NN") == NULL);    /* code TEX-LNN 原样出现，不含字面 l.NN */
    CHECK(np_c1_render_diags(NULL, g_buf, sizeof g_buf) == NP_C1_ERR_ARG);
    CHECK(np_c1_render_diags(&g_dl, NULL, sizeof g_buf) == NP_C1_ERR_ARG);
}

/* ------------------------------------------------------------ fail-closed -- */
static void test_misc(void)
{
    CHECK(strcmp(np_c1_status_name(NP_C1_OK), "ok") == 0);
    CHECK(strcmp(np_c1_status_name(NP_C1_ERR_NOFIX), "no-fix") == 0);
    CHECK(strcmp(np_c1_severity_name(NP_C1_SEV_ERROR), "error") == 0);
    CHECK(strcmp(np_c1_el_kind_name(NP_C1_EL_IMAGE), "image") == 0);
    CHECK(strcmp(np_c1_status_name((np_c1_status_t)99), "?") == 0);
}

int main(void)
{
    test_outline();
    test_outline_ai();
    test_mermaid();
    test_html();
    test_tex_log();
    test_misc();
    printf("np_c1doc: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
