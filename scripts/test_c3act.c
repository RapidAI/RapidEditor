/* test_c3act.c — C3 智能动作包 单元测试（纯 C99，无 CUI）。
 * 运行目录约定：runIn=repo。 */
#include "np_c3act.h"

#include <stdio.h>
#include <string.h>

static int g_pass = 0, g_fail = 0;
#define CHECK(cond) do { \
    if (cond) { ++g_pass; } \
    else { ++g_fail; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

static np_c3_package_t g_pkg;                 /* ~25KB → static 防 MSVC 栈溢出 */
static np_c3_action_t g_acts[NP_C3_MAX_ACTIONS + 4];
static char g_buf[NP_C3_MAX_EXPORT + 512];
static char g_log[NP_C3_MAX_RENDER];
static char g_msg[256];

/* 基本动作样例 */
static void make_act(np_c3_action_t *a)
{
    memset(a, 0, sizeof *a);
    snprintf(a->name, sizeof a->name, "整理成周报");
    snprintf(a->inst, sizeof a->inst, "把下面的工作记录整理成周报，按【本周进展/风险/下周计划】分节。");
    a->track = NP_C3_TRACK_TEXT;
    snprintf(a->filetypes, sizeof a->filetypes, "*.md,*.txt");
    a->ctx = NP_C3_CTX_SELECTION;
    a->out = NP_C3_OUT_ANSWER;
}

/* ------------------------------------------------------- 枚举名/解析 -- */
static void test_enums(void)
{
    CHECK(strcmp(np_c3_track_name(NP_C3_TRACK_TEXT), "text") == 0);
    CHECK(strcmp(np_c3_track_name(NP_C3_TRACK_BOTH), "both") == 0);
    CHECK(strcmp(np_c3_ctx_name(NP_C3_CTX_FILE), "file") == 0);
    CHECK(strcmp(np_c3_out_name(NP_C3_OUT_INSERT), "insert") == 0);
    CHECK(strcmp(np_c3_track_name(-1), "?") == 0);
    CHECK(strcmp(np_c3_out_name(99), "?") == 0);

    CHECK(np_c3_track_parse("text") == NP_C3_TRACK_TEXT);
    CHECK(np_c3_track_parse("binary") == NP_C3_TRACK_BINARY);
    CHECK(np_c3_track_parse("both") == NP_C3_TRACK_BOTH);
    CHECK(np_c3_track_parse("Binary") == -1);          /* 大小写敏感 */
    CHECK(np_c3_ctx_parse("selection") == NP_C3_CTX_SELECTION);
    CHECK(np_c3_ctx_parse("full") == NP_C3_CTX_FULL);
    CHECK(np_c3_ctx_parse("") == -1);
    CHECK(np_c3_out_parse("diff") == NP_C3_OUT_DIFF);
    CHECK(np_c3_out_parse("copy") == NP_C3_OUT_COPY);
    CHECK(np_c3_out_parse("nope") == -1);
    CHECK(np_c3_track_parse(NULL) == -1);
}

/* ------------------------------------------------------------ 导出 -- */
static void test_export(void)
{
    np_c3_action_t acts[2];
    np_c3_status_t st;
    make_act(&acts[0]);
    memset(&acts[1], 0, sizeof acts[1]);
    snprintf(acts[1].name, sizeof acts[1].name, "PNG 结构注释");
    snprintf(acts[1].inst, sizeof acts[1].inst, "解释该 PNG 头部块结构");
    acts[1].track = NP_C3_TRACK_BINARY;
    snprintf(acts[1].magic, sizeof acts[1].magic, "89 50 4E 47");
    acts[1].ctx = NP_C3_CTX_NONE;
    acts[1].out = NP_C3_OUT_DIFF;

    st = np_c3_export(acts, 2, "团队动作包", "1.2", "zhang",
                      g_buf, sizeof g_buf);
    CHECK(st == NP_C3_OK);
    CHECK(strstr(g_buf, "\"package\": \"团队动作包\"") != NULL);
    CHECK(strstr(g_buf, "\"version\": \"1.2\"") != NULL);
    CHECK(strstr(g_buf, "\"author\": \"zhang\"") != NULL);
    CHECK(strstr(g_buf, "\"track\": \"text\"") != NULL);
    CHECK(strstr(g_buf, "\"track\": \"binary\"") != NULL);
    CHECK(strstr(g_buf, "\"magic\": \"89 50 4E 47\"") != NULL);
    CHECK(strstr(g_buf, "\"filetypes\": [\"*.md\", \"*.txt\"]") != NULL);
    CHECK(strstr(g_buf, "\"output\": \"diff\"") != NULL);
    CHECK(strstr(g_buf, "\"instruction\": \"解释该 PNG 头部块结构\"") != NULL);

    /* NULL 容量/参数 */
    CHECK(np_c3_export(acts, 2, "p", NULL, NULL, NULL, 10) == NP_C3_ERR_ARG);
    CHECK(np_c3_export(NULL, 2, "p", NULL, NULL, g_buf, sizeof g_buf)
          == NP_C3_ERR_ARG);
    CHECK(np_c3_export(acts, -1, "p", NULL, NULL, g_buf, sizeof g_buf)
          == NP_C3_ERR_ARG);
    /* 超量 → ERR_FULL */
    CHECK(np_c3_export(acts, NP_C3_MAX_ACTIONS + 1, "p", NULL, NULL,
                       g_buf, sizeof g_buf) == NP_C3_ERR_FULL);
    /* 空包可导出（0 条） */
    st = np_c3_export(NULL, 0, "empty", NULL, NULL, g_buf, sizeof g_buf);
    CHECK(st == NP_C3_OK);
    CHECK(strstr(g_buf, "\"actions\": [\n  ]") != NULL);

    /* 容量不足 → ERR_FULL 且不出半截 JSON */
    st = np_c3_export(acts, 2, "p", "1.0", "a", g_buf, 32);
    CHECK(st == NP_C3_ERR_FULL);
    CHECK(g_buf[0] == '\0');
}

/* ------------------------------------------------- 导出→导入 往返 -- */
static void test_roundtrip(void)
{
    np_c3_action_t acts[2];
    int line = 0;
    np_c3_status_t st;
    make_act(&acts[0]);
    memset(&acts[1], 0, sizeof acts[1]);
    snprintf(acts[1].name, sizeof acts[1].name, "二进制头解释");
    snprintf(acts[1].inst, sizeof acts[1].inst, "解释该文件的二进制头部结构，逐字段给出候选含义。");
    acts[1].track = NP_C3_TRACK_BOTH;
    snprintf(acts[1].magic, sizeof acts[1].magic, "89504E47");
    acts[1].ctx = NP_C3_CTX_FULL;
    acts[1].out = NP_C3_OUT_COPY;

    st = np_c3_export(acts, 2, "往返包", "0.1", "", g_buf, sizeof g_buf);
    CHECK(st == NP_C3_OK);
    st = np_c3_parse(g_buf, &g_pkg, &line);
    CHECK(st == NP_C3_OK);
    CHECK(line == 0);
    CHECK(strcmp(g_pkg.pkg_name, "往返包") == 0);
    CHECK(strcmp(g_pkg.version, "0.1") == 0);
    CHECK(g_pkg.author[0] == '\0');
    CHECK(g_pkg.n == 2);
    CHECK(strcmp(g_pkg.actions[0].name, "整理成周报") == 0);
    CHECK(g_pkg.actions[0].track == NP_C3_TRACK_TEXT);
    CHECK(strcmp(g_pkg.actions[0].filetypes, "*.md,*.txt") == 0);
    CHECK(g_pkg.actions[0].ctx == NP_C3_CTX_SELECTION);
    CHECK(g_pkg.actions[0].out == NP_C3_OUT_ANSWER);
    CHECK(g_pkg.actions[0].magic[0] == '\0');
    CHECK(g_pkg.actions[1].track == NP_C3_TRACK_BOTH);
    CHECK(strcmp(g_pkg.actions[1].magic, "89504E47") == 0);
    CHECK(g_pkg.actions[1].ctx == NP_C3_CTX_FULL);
    CHECK(g_pkg.actions[1].out == NP_C3_OUT_COPY);

    /* 校验通过 */
    CHECK(np_c3_validate(&g_pkg, g_msg, sizeof g_msg) == NP_C3_OK);
    CHECK(np_c3_validate(&g_pkg, NULL, 0) == NP_C3_OK);

    /* 复查：非法包 */
    {
        np_c3_package_t bad = g_pkg;
        bad.pkg_name[0] = '\0';
        CHECK(np_c3_validate(&bad, g_msg, sizeof g_msg) == NP_C3_ERR_BAD);
        CHECK(strstr(g_msg, "包名") != NULL);
        bad = g_pkg;
        bad.n = 0;
        CHECK(np_c3_validate(&bad, g_msg, sizeof g_msg) == NP_C3_ERR_BAD);
        bad = g_pkg;
        bad.actions[0].name[0] = '\0';
        CHECK(np_c3_validate(&bad, g_msg, sizeof g_msg) == NP_C3_ERR_BAD);
        bad = g_pkg;
        bad.actions[0].track = -2;
        CHECK(np_c3_validate(&bad, g_msg, sizeof g_msg) == NP_C3_ERR_BAD);
        CHECK(np_c3_validate(NULL, g_msg, sizeof g_msg) == NP_C3_ERR_ARG);
    }
}

/* ------------------------------------------------------ 转义/UTF-8 -- */
static void test_escapes(void)
{
    np_c3_action_t acts[1];
    int line = 0;
    make_act(&acts[0]);
    /* 名称带引号/反斜杠；指令含换行、制表、控制字符、中文与 emoji 代理对 */
    snprintf(acts[0].name, sizeof acts[0].name, "quote\\name");
    snprintf(acts[0].inst, sizeof acts[0].inst, "line1\nline2\tend\x01 mid \"q\" \\ back \xe4\xb8\xad\xe6\x96\x87");
    CHECK(np_c3_export(acts, 1, "esc", NULL, NULL, g_buf, sizeof g_buf)
          == NP_C3_OK);
    CHECK(strstr(g_buf, "\\n") != NULL);
    CHECK(strstr(g_buf, "\\t") != NULL);
    CHECK(strstr(g_buf, "\\u0001") != NULL);
    CHECK(strstr(g_buf, "\\\"q\\\"") != NULL);
    CHECK(strstr(g_buf, "\\\\") != NULL);       /* 1 个反斜杠 → JSON 中 2 个 */

    CHECK(np_c3_parse(g_buf, &g_pkg, &line) == NP_C3_OK);
    CHECK(strcmp(g_pkg.actions[0].name, "quote\\name") == 0);
    CHECK(strcmp(g_pkg.actions[0].inst,
                 "line1\nline2\tend\x01 mid \"q\" \\ back \xe4\xb8\xad\xe6\x96\x87") == 0);

    /* \uXXXX 十六进制转义与代理对 */
    {
        /* 手工构造含 \uXXXX 转义的 JSON（源码里写 \\u 以进入 JSON 转义层） */
        const char *json =
            "{\n  \"package\": \"u\",\n  \"actions\": [\n    {\n"
            "      \"name\": \"a1\",\n"
            "      \"instruction\": \"\\u4e2d\\u6587\\ud83d\\ude00 end\"\n"
            "    }\n  ]\n}\n";
        CHECK(np_c3_parse(json, &g_pkg, &line) == NP_C3_OK);
        CHECK(strcmp(g_pkg.actions[0].inst,
                     "\xe4\xb8\xad\xe6\x96\x87\xf0\x9f\x98\x80 end") == 0);
    }
    /* 孤立高代理 → 拒绝 */
    {
        const char *json =
            "{ \"package\": \"u\", \"actions\": [ { \"name\": \"a\", "
            "\"instruction\": \"\\ud83d x\" } ] }";
        CHECK(np_c3_parse(json, &g_pkg, &line) == NP_C3_ERR_BAD);
    }
    /* 未知 \\q 转义 → ERR_PARSE */
    {
        const char *json =
            "{ \"package\": \"u\", \"actions\": [ { \"name\": \"a\", "
            "\"instruction\": \"bad \\q escape\" } ] }";
        CHECK(np_c3_parse(json, &g_pkg, &line) == NP_C3_ERR_PARSE);
    }
}

/* ----------------------------------------------------- filetypes 形态 -- */
static void test_filetypes(void)
{
    int line = 0;
    /* 数组形态 */
    {
        const char *json =
            "{ \"package\": \"ft\", \"actions\": [ { \"name\": \"n\", "
            "\"instruction\": \"i\", \"filetypes\": [\"*.md\", \"*.tex\"] } ] }";
        CHECK(np_c3_parse(json, &g_pkg, &line) == NP_C3_OK);
        CHECK(strcmp(g_pkg.actions[0].filetypes, "*.md,*.tex") == 0);
    }
    /* 单字符串形态 */
    {
        const char *json =
            "{ \"package\": \"ft\", \"actions\": [ { \"name\": \"n\", "
            "\"instruction\": \"i\", \"filetypes\": \"*.py,*.c\" } ] }";
        CHECK(np_c3_parse(json, &g_pkg, &line) == NP_C3_OK);
        CHECK(strcmp(g_pkg.actions[0].filetypes, "*.py,*.c") == 0);
    }
    /* 非法条目（缺 *. 前缀）→ ERR_BAD */
    {
        const char *json =
            "{ \"package\": \"ft\", \"actions\": [ { \"name\": \"n\", "
            "\"instruction\": \"i\", \"filetypes\": [\"md\"] } ] }";
        CHECK(np_c3_parse(json, &g_pkg, &line) == NP_C3_ERR_BAD);
    }
    /* 条目含 '|' → ERR_BAD（与 meta 单行键冲突） */
    {
        const char *json =
            "{ \"package\": \"ft\", \"actions\": [ { \"name\": \"n\", "
            "\"instruction\": \"i\", \"filetypes\": [\"*.a|b\"] } ] }";
        CHECK(np_c3_parse(json, &g_pkg, &line) == NP_C3_ERR_BAD);
    }
    /* magic 非法字符 → ERR_BAD */
    {
        const char *json =
            "{ \"package\": \"ft\", \"actions\": [ { \"name\": \"n\", "
            "\"instruction\": \"i\", \"magic\": \"89 5G\" } ] }";
        CHECK(np_c3_parse(json, &g_pkg, &line) == NP_C3_ERR_BAD);
    }
    /* 未知枚举 → ERR_BAD */
    {
        const char *json =
            "{ \"package\": \"ft\", \"actions\": [ { \"name\": \"n\", "
            "\"instruction\": \"i\", \"track\": \"audio\" } ] }";
        CHECK(np_c3_parse(json, &g_pkg, &line) == NP_C3_ERR_BAD);
        CHECK(line >= 1);
    }
}

/* ------------------------------------------------------ 解析失败面 -- */
static void test_parse_errors(void)
{
    int line = -1;
    CHECK(np_c3_parse(NULL, &g_pkg, &line) == NP_C3_ERR_ARG);
    /* NULL pkg 单独验证 */
    CHECK(np_c3_parse("{\"package\":\"p\",\"actions\":[]}", NULL, NULL)
          == NP_C3_ERR_ARG);

    /* 非对象开头 */
    CHECK(np_c3_parse("not json", &g_pkg, &line) == NP_C3_ERR_PARSE);
    CHECK(line == 1);
    /* 截断 */
    CHECK(np_c3_parse("{\"package\": \"p\", \"actions\": [ { \"name\": \"a\"",
                      &g_pkg, &line) == NP_C3_ERR_PARSE);
    /* 缺 instruction */
    CHECK(np_c3_parse("{\"package\":\"p\",\"actions\":[{\"name\":\"a\"}]}",
                      &g_pkg, &line) == NP_C3_ERR_BAD);
    /* 缺 name */
    CHECK(np_c3_parse("{\"package\":\"p\",\"actions\":[{\"instruction\":\"i\"}]}",
                      &g_pkg, &line) == NP_C3_ERR_BAD);
    /* name 为空 */
    CHECK(np_c3_parse("{\"package\":\"p\",\"actions\":[{\"name\":\"\","
                      "\"instruction\":\"i\"}]}", &g_pkg, &line) == NP_C3_ERR_BAD);
    /* 空动作对象 */
    CHECK(np_c3_parse("{\"package\":\"p\",\"actions\":[{}]}",
                      &g_pkg, &line) == NP_C3_ERR_BAD);
    /* package 为空 / 缺失 */
    CHECK(np_c3_parse("{\"actions\":[{\"name\":\"a\",\"instruction\":\"i\"}]}",
                      &g_pkg, &line) == NP_C3_ERR_BAD);
    /* actions 为空数组 → 至少一条 */
    CHECK(np_c3_parse("{\"package\":\"p\",\"actions\":[]}",
                      &g_pkg, &line) == NP_C3_ERR_BAD);
    /* 尾部垃圾 */
    CHECK(np_c3_parse("{\"package\":\"p\",\"actions\":[{\"name\":\"a\","
                      "\"instruction\":\"i\"}]} trailing",
                      &g_pkg, &line) == NP_C3_ERR_PARSE);
    /* 字符串未闭合（跨行禁止） */
    CHECK(np_c3_parse("{\"package\":\"p\",\"actions\":[{\"name\":\"a\nb\","
                      "\"instruction\":\"i\"}]}", &g_pkg, &line) == NP_C3_ERR_PARSE);
    /* 超长 name → ERR_BAD */
    {
        char big[4096];
        size_t i;
        snprintf(big, sizeof big, "{\"package\":\"p\",\"actions\":[{\"name\":\"");
        for (i = strlen(big); i < sizeof big - 32; ++i) big[i] = 'x';
        memcpy(big + i, "\",\"instruction\":\"i\"}]}", sizeof "\",\"instruction\":\"i\"}]}");
        CHECK(np_c3_parse(big, &g_pkg, &line) == NP_C3_ERR_BAD);
    }
    /* 超量动作 → ERR_FULL */
    {
        char big[NP_C3_MAX_EXPORT + 1024];
        size_t pos = 0;
        int k;
        static const char *head = "{\"package\":\"p\",\"actions\":[";
        static const char *one = "{\"name\":\"a\",\"instruction\":\"i\"}";
        snprintf(big, sizeof big, "%s", head);
        pos = strlen(head);
        for (k = 0; k < NP_C3_MAX_ACTIONS + 1; ++k) {
            if (k > 0) big[pos++] = ',';
            memcpy(big + pos, one, strlen(one));
            pos += strlen(one);
        }
        memcpy(big + pos, "]}", sizeof "]}");
        CHECK(np_c3_parse(big, &g_pkg, &line) == NP_C3_ERR_FULL);
    }
    /* 未知键跳过（含对象/数组/数字/null 值） */
    {
        const char *json =
            "{ \"package\": \"p\", \"extra\": { \"x\": [1, 2, {\"y\": null}] }, "
            "\"note\": \"anything at all\", \"n2\": 42.5, \"flag\": true, "
            "\"actions\": [ { \"name\": \"a\", \"instruction\": \"i\", "
            "\"zzz\": { \"deep\": [[1], 2] } } ] }";
        CHECK(np_c3_parse(json, &g_pkg, &line) == NP_C3_OK);
        CHECK(g_pkg.n == 1);
        CHECK(strcmp(g_pkg.actions[0].name, "a") == 0);
        CHECK(g_pkg.actions[0].track == NP_C3_TRACK_BOTH);   /* 默认值 */
        CHECK(g_pkg.actions[0].ctx == NP_C3_CTX_SELECTION);
        CHECK(g_pkg.actions[0].out == NP_C3_OUT_ANSWER);
    }
    /* 深度超限 → ERR_BAD */
    {
        char big[2048];
        size_t blen;
        int k;
        snprintf(big, sizeof big, "{\"package\":\"p\",\"actions\":[{\"name\":\"a\","
                    "\"instruction\":\"i\",\"deep\":");
        blen = strlen(big);
        for (k = 0; k < 40; ++k) big[blen++] = '[';
        big[blen++] = '1';
        for (k = 0; k < 40; ++k) big[blen++] = ']';
        memcpy(big + blen, "}]}", sizeof "}]}");
        CHECK(np_c3_parse(big, &g_pkg, &line) == NP_C3_ERR_BAD);
    }
}

/* ------------------------------------------------------------ 合并 -- */
static void test_merge(void)
{
    np_c3_status_t st;
    int count, line = 0;
    np_c3_action_t a1, a3;
    make_act(&a1);                              /* 整理成周报 */

    /* 包：a1（同名替换）+ a3（新增） */
    memset(&a3, 0, sizeof a3);
    snprintf(a3.name, sizeof a3.name, "新动作");
    snprintf(a3.inst, sizeof a3.inst, "新指令");
    a3.track = NP_C3_TRACK_TEXT;
    a3.ctx = NP_C3_CTX_FILE;
    a3.out = NP_C3_OUT_COPY;
    CHECK(np_c3_export((np_c3_action_t[]){ a1, a3 }, 2, "合并包", NULL, NULL,
                       g_buf, sizeof g_buf) == NP_C3_OK);
    CHECK(np_c3_parse(g_buf, &g_pkg, &line) == NP_C3_OK);

    /* ---- 同名替换 + 新名追加 ---- */
    g_acts[0] = a1;
    snprintf(g_acts[0].inst, sizeof g_acts[0].inst, "旧版指令");          /* 表里已有同名但旧内容 */
    count = 1;
    g_log[0] = '\0';
    st = np_c3_merge(&g_pkg, g_acts, &count, NP_C3_MAX_ACTIONS, g_log,
                     sizeof g_log);
    CHECK(st == NP_C3_OK);
    CHECK(count == 2);
    CHECK(strcmp(g_acts[0].inst,
                 "把下面的工作记录整理成周报，按【本周进展/风险/下周计划】分节。")
          == 0);
    CHECK(strcmp(g_acts[1].name, "新动作") == 0);
    CHECK(strcmp(g_acts[1].inst, "新指令") == 0);
    CHECK(g_acts[1].ctx == NP_C3_CTX_FILE);
    CHECK(strstr(g_log, "替换: 整理成周报") != NULL);
    CHECK(strstr(g_log, "新增: 新动作") != NULL);
    CHECK(strstr(g_log, "汇总: 新增 1 · 替换 1 · 共 2") != NULL);

    /* ---- 容量不足 → ERR_FULL 且原表不变 ---- */
    count = NP_C3_MAX_ACTIONS - 1;              /* 再加 2 条会超 */
    memset(g_acts, 0, sizeof(np_c3_action_t) * (size_t)count);
    snprintf(g_acts[0].name, sizeof g_acts[0].name, "filler");
    snprintf(g_acts[0].inst, sizeof g_acts[0].inst, "x");
    st = np_c3_merge(&g_pkg, g_acts, &count, NP_C3_MAX_ACTIONS, NULL, 0);
    CHECK(st == NP_C3_ERR_FULL);
    CHECK(count == NP_C3_MAX_ACTIONS - 1);
    CHECK(strcmp(g_acts[0].name, "filler") == 0);

    /* ---- 非法包拒绝合并 ---- */
    {
        np_c3_package_t bad = g_pkg;
        bad.actions[0].name[0] = '\0';
        CHECK(np_c3_merge(&bad, g_acts, &count, NP_C3_MAX_ACTIONS, NULL, 0)
              == NP_C3_ERR_BAD);
    }
    CHECK(np_c3_merge(NULL, g_acts, &count, NP_C3_MAX_ACTIONS, NULL, 0)
          == NP_C3_ERR_ARG);
    {
        int neg = -1;
        CHECK(np_c3_merge(&g_pkg, g_acts, &neg, NP_C3_MAX_ACTIONS, NULL, 0)
              == NP_C3_ERR_ARG);
    }
}

/* --------------------------------------------------- 适用性判定 -- */
static void test_matches(void)
{
    np_c3_action_t a;
    static const unsigned char png[8] = { 0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A };
    static const unsigned char zip[4] = { 'P', 'K', 0x03, 0x04 };

    make_act(&a);                               /* filetypes=*.md,*.txt magic 空 */
    CHECK(np_c3_matches_file(&a, "notes.md", NULL, 0) == true);
    CHECK(np_c3_matches_file(&a, "NOTES.TXT", NULL, 0) == true);   /* 大小写 */
    CHECK(np_c3_matches_file(&a, "IMG.png", NULL, 0) == false);
    CHECK(np_c3_matches_file(&a, "archive.tar.gz", NULL, 0) == false); /* gz≠md */
    CHECK(np_c3_matches_file(&a, "noext", NULL, 0) == false);
    CHECK(np_c3_matches_file(&a, NULL, NULL, 0) == false);

    /* 全空过滤 = 适配一切 */
    a.filetypes[0] = '\0';
    CHECK(np_c3_matches_file(&a, "anything.bin", NULL, 0) == true);
    CHECK(np_c3_matches_file(&a, NULL, NULL, 0) == true);

    /* 魔数命中/不命中 */
    snprintf(a.magic, sizeof a.magic, "89504E47");
    CHECK(np_c3_matches_file(&a, "x.bin", png, sizeof png) == true);
    CHECK(np_c3_matches_file(&a, "x.bin", zip, sizeof zip) == false);
    CHECK(np_c3_matches_file(&a, "x.bin", png, 3) == false);       /* 太短 */
    CHECK(np_c3_matches_file(&a, "x.bin", NULL, 0) == false);      /* 无内容 */
    /* 带空格魔数等价 */
    snprintf(a.magic, sizeof a.magic, "89 50 4E 47");
    CHECK(np_c3_matches_file(&a, "x.bin", png, sizeof png) == true);

    /* 魔数非法（悬挂半字节）→ fail-closed false */
    snprintf(a.magic, sizeof a.magic, "89504E4");
    CHECK(np_c3_matches_file(&a, "x.bin", png, sizeof png) == false);
    /* 全空格魔数 → 无有效字节 → false */
    snprintf(a.magic, sizeof a.magic, "   ");
    CHECK(np_c3_matches_file(&a, "x.bin", png, sizeof png) == false);

    /* filetypes 与 magic 同时约束 = AND */
    make_act(&a);
    snprintf(a.magic, sizeof a.magic, "89504E47");
    CHECK(np_c3_matches_file(&a, "x.md", png, sizeof png) == true);
    CHECK(np_c3_matches_file(&a, "x.md", zip, sizeof zip) == false);
    CHECK(np_c3_matches_file(&a, "x.png", png, sizeof png) == false);

    CHECK(np_c3_matches_file(NULL, "a.md", NULL, 0) == false);
}

/* ------------------------------------------------------------ 报告 -- */
static void test_render(void)
{
    int line = 0;
    np_c3_action_t acts[2];
    make_act(&acts[0]);
    memset(&acts[1], 0, sizeof acts[1]);
    snprintf(acts[1].name, sizeof acts[1].name, "PNG 头解释");
    snprintf(acts[1].inst, sizeof acts[1].inst, "解释 PNG 头部");
    acts[1].track = NP_C3_TRACK_BINARY;
    snprintf(acts[1].magic, sizeof acts[1].magic, "89504E47");
    CHECK(np_c3_export(acts, 2, "渲染包", "2.0", "li", g_buf, sizeof g_buf)
          == NP_C3_OK);
    CHECK(np_c3_parse(g_buf, &g_pkg, &line) == NP_C3_OK);
    CHECK(np_c3_render(&g_pkg, g_log, sizeof g_log) == NP_C3_OK);
    CHECK(strstr(g_log, "# 动作规则包：渲染包") != NULL);
    CHECK(strstr(g_log, "v2.0") != NULL);
    CHECK(strstr(g_log, "li") != NULL);
    CHECK(strstr(g_log, "整理成周报") != NULL);
    CHECK(strstr(g_log, "轨道: text") != NULL);
    CHECK(strstr(g_log, "轨道: binary") != NULL);
    CHECK(strstr(g_log, "魔数: 89504E47") != NULL);
    CHECK(strstr(g_log, "共 2 条动作") != NULL);
    /* 非法包拒绝渲染 */
    {
        np_c3_package_t bad = g_pkg;
        bad.n = 0;
        CHECK(np_c3_render(&bad, g_log, sizeof g_log) == NP_C3_ERR_BAD);
    }
    CHECK(np_c3_render(&g_pkg, NULL, 10) == NP_C3_ERR_ARG);
}

/* ------------------------------------------------- config.ini 元数据 -- */
static void test_meta(void)
{
    np_c3_action_t a, b;
    char packed[NP_C3_FILETYPES_CAP + NP_C3_MAGIC_CAP + NP_C3_NAME_CAP];

    make_act(&a);
    CHECK(np_c3_meta_pack(&a, packed, sizeof packed) == NP_C3_OK);
    CHECK(strcmp(packed, "text|*.md,*.txt||selection|answer") == 0);
    CHECK(np_c3_meta_unpack(packed, &b) == NP_C3_OK);
    CHECK(b.track == a.track && b.ctx == a.ctx && b.out == a.out);
    CHECK(strcmp(b.filetypes, a.filetypes) == 0);
    CHECK(b.magic[0] == '\0');

    /* 全字段往返（二进制轨 + 魔数） */
    a.track = NP_C3_TRACK_BINARY;
    a.ctx = NP_C3_CTX_NONE;
    a.out = NP_C3_OUT_DIFF;
    snprintf(a.magic, sizeof a.magic, "89504E47");
    CHECK(np_c3_meta_pack(&a, packed, sizeof packed) == NP_C3_OK);
    CHECK(strcmp(packed, "binary|*.md,*.txt|89504E47|none|diff") == 0);
    CHECK(np_c3_meta_unpack(packed, &b) == NP_C3_OK);
    CHECK(b.track == NP_C3_TRACK_BINARY);
    CHECK(strcmp(b.magic, "89504E47") == 0);
    CHECK(b.ctx == NP_C3_CTX_NONE && b.out == NP_C3_OUT_DIFF);

    /* 段数≠5 → ERR_BAD */
    CHECK(np_c3_meta_unpack("text|||selection", &b) == NP_C3_ERR_BAD);
    CHECK(np_c3_meta_unpack("text|||selection|answer|extra", &b) == NP_C3_ERR_BAD);
    /* 未知枚举 → ERR_BAD */
    CHECK(np_c3_meta_unpack("audio|||selection|answer", &b) == NP_C3_ERR_BAD);
    CHECK(np_c3_meta_unpack("text|||sel|answer", &b) == NP_C3_ERR_BAD);
    CHECK(np_c3_meta_unpack("text|||selection|cop", &b) == NP_C3_ERR_BAD);
    /* filetypes 超长 → ERR_BAD */
    {
        char big[NP_C3_FILETYPES_CAP + 64];
        size_t i;
        snprintf(big, sizeof big, "text|");
        for (i = 5; i < sizeof big - 20; ++i) big[i] = 'x';
        memcpy(big + i, "||selection|answer", sizeof "||selection|answer");
        CHECK(np_c3_meta_unpack(big, &b) == NP_C3_ERR_BAD);
    }
    /* '|' 在字段中 → 打包拒绝 */
    snprintf(a.filetypes, sizeof a.filetypes, "*.a|b");
    CHECK(np_c3_meta_pack(&a, packed, sizeof packed) == NP_C3_ERR_BAD);
    CHECK(np_c3_meta_pack(NULL, packed, sizeof packed) == NP_C3_ERR_ARG);
    CHECK(np_c3_meta_unpack(NULL, &b) == NP_C3_ERR_ARG);
}

int main(void)
{
    test_enums();
    test_export();
    test_roundtrip();
    test_escapes();
    test_filetypes();
    test_parse_errors();
    test_merge();
    test_matches();
    test_render();
    test_meta();

    printf("test_c3act: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
