/* test_skillsearch.c — X3 搜索源路由补齐单测。
 * 覆盖：内置源/源校验、查询词与优先级路由、注入式 mock 搜索、JSON 命中解析、
 * sha256 与域名门禁、fallback、审计摘要、单行源配置往返与损坏输入拒绝。
 * runIn = repo（无文件 IO、无网络）。
 */
#include "np_skillsearch.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks = 0, fails = 0;
#define CHECK(x) do { ++checks; if (!(x)) { \
    printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); ++fails; } } while (0)

#define SHA64 "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"

static void sig_init(np_gd_signal_t *s, const char *task, const char *failure)
{
    memset(s, 0, sizeof *s);
    snprintf(s->task, sizeof s->task, "%s", task);
    snprintf(s->failure, sizeof s->failure, "%s", failure);
}

/* mock transport：返回堆 buffer（按 np_sp_fetch_fn 契约）。 */
static char *fetch_ok(const char *url, const char *method, const char *secret,
                      int timeout, void *user, int *status)
{
    const char *json = (const char *)user;
    char *p;
    (void)url; (void)method; (void)secret; (void)timeout;
    if (status) *status = 200;
    if (!json) return NULL;
    p = (char *)malloc(strlen(json) + 1);
    if (p) memcpy(p, json, strlen(json) + 1);
    return p;
}

static char *fetch_fail(const char *url, const char *method, const char *secret,
                        int timeout, void *user, int *status)
{
    (void)url; (void)method; (void)secret; (void)timeout; (void)user;
    if (status) *status = 503;
    return NULL;
}

static const char *secret_env(const char *ref, void *user)
{
    (void)ref; (void)user;
    return "mock-token";
}

/* ------------------------------------------------- 源表 -- */
static void test_sources(void)
{
    np_x3_sources_t ss;
    np_x3_source_t s;

    np_x3_sources_init(&ss);
    CHECK(ss.n == 3);
    CHECK(strcmp(ss.it[0].name, "skillhub") == 0);
    CHECK(strcmp(ss.it[1].name, "github") == 0);
    CHECK(strcmp(ss.it[2].name, "enterprise-mirror") == 0);
    CHECK(ss.it[0].enabled && !ss.it[1].enabled && !ss.it[2].enabled);
    CHECK(ss.it[0].domain_allow[0] == '\0');   /* 空白名单 fail-closed */
    CHECK(np_x3_source_get(&ss, "github") == &ss.it[1]);
    CHECK(np_x3_source_get(&ss, "nope") == NULL);
    CHECK(np_x3_source_get(NULL, "github") == NULL);
    CHECK(!np_x3_source_set_enabled(&ss, "nope", true));
    CHECK(np_x3_source_set_enabled(&ss, "github", true));
    CHECK(ss.it[1].enabled);
    np_x3_sources_init(NULL);

    memset(&s, 0, sizeof s);
    snprintf(s.name, sizeof s.name, "custom");
    s.kind = NP_X3_SRC_CUSTOM;
    snprintf(s.endpoint, sizeof s.endpoint, "https://x.example/q={query}");
    snprintf(s.domain_allow, sizeof s.domain_allow, "x.example");
    snprintf(s.auth_ref, sizeof s.auth_ref, "-");
    s.enabled = true; s.priority = 50; s.timeout_sec = 5;
    CHECK(np_x3_source_add(&ss, &s));
    CHECK(ss.n == 4);
    CHECK(!np_x3_source_add(&ss, &s));                   /* 重名拒绝 */
    {
        np_x3_source_t bad = s;
        snprintf(bad.name, sizeof bad.name, "bad1");
        snprintf(bad.endpoint, sizeof bad.endpoint, "https://x.example/no-query");
        CHECK(!np_x3_source_add(&ss, &bad));
        bad = s; snprintf(bad.name, sizeof bad.name, "bad2");
        snprintf(bad.domain_allow, sizeof bad.domain_allow, "");
        CHECK(!np_x3_source_add(&ss, &bad));
        bad = s; snprintf(bad.name, sizeof bad.name, "bad3");
        snprintf(bad.endpoint, sizeof bad.endpoint, "https://x.example/q={query}|x");
        CHECK(!np_x3_source_add(&ss, &bad));
        bad = s; snprintf(bad.name, sizeof bad.name, "bad4");
        bad.priority = 101;
        CHECK(!np_x3_source_add(&ss, &bad));
        bad = s; snprintf(bad.name, sizeof bad.name, "bad5");
        bad.timeout_sec = 0;
        CHECK(!np_x3_source_add(&ss, &bad));
    }
    CHECK(strcmp(np_x3_status_name(NP_X3_OK), "OK") == 0);
    CHECK(strcmp(np_x3_status_name(NP_X3_ERR_BLOCKED), "BLOCKED") == 0);
    CHECK(strcmp(np_x3_status_name((np_x3_status_t)99), "?") == 0);
}

/* ------------------------------------------------- 路由 -- */
static void test_route(void)
{
    np_x3_sources_t ss;
    np_gd_signal_t sig;
    np_x3_route_t r, keep;

    np_x3_sources_init(&ss);
    sig_init(&sig, "Decompile LoongArch functions", "missing decompiler backend");

    CHECK(np_x3_route(&ss, &sig, &r));
    CHECK(strcmp(r.query, "skill+Decompile+LoongArch+functions") == 0);
    CHECK(r.order_n == 1);                  /* 只有 skillhub 启用 */
    CHECK(strcmp(r.order[0], "skillhub") == 0);

    np_x3_source_set_enabled(&ss, "github", true);
    CHECK(np_x3_route(&ss, &sig, &r));
    CHECK(r.order_n == 2);
    CHECK(strcmp(r.order[0], "skillhub") == 0); /* 60 > github 的 40 */

    np_x3_source_set_enabled(&ss, "enterprise-mirror", true);
    CHECK(np_x3_route(&ss, &sig, &r));
    CHECK(r.order_n == 3);
    CHECK(strcmp(r.order[0], "enterprise-mirror") == 0);

    /* 禁用内置源后，新增源仍按 priority 排序（曾按原表下标比较导致倒序） */
    {
        np_x3_source_t s;
        np_x3_sources_init(&ss);
        (void)np_x3_source_set_enabled(&ss, "skillhub", false);
        (void)np_x3_source_set_enabled(&ss, "github", false);
        (void)np_x3_source_set_enabled(&ss, "enterprise-mirror", false);
        memset(&s, 0, sizeof s);
        snprintf(s.name, sizeof s.name, "low");
        s.kind = NP_X3_SRC_CUSTOM;
        snprintf(s.endpoint, sizeof s.endpoint, "https://low.example/api?q={query}");
        snprintf(s.domain_allow, sizeof s.domain_allow, "low.example");
        snprintf(s.auth_ref, sizeof s.auth_ref, "-");
        s.enabled = true; s.priority = 80; s.timeout_sec = 5;
        CHECK(np_x3_source_add(&ss, &s));
        snprintf(s.name, sizeof s.name, "high");
        snprintf(s.endpoint, sizeof s.endpoint, "https://high.example/api?q={query}");
        snprintf(s.domain_allow, sizeof s.domain_allow, "high.example");
        s.priority = 90;
        CHECK(np_x3_source_add(&ss, &s));
        CHECK(np_x3_route(&ss, &sig, &r));
        CHECK(r.order_n == 2);
        CHECK(strcmp(r.order[0], "high") == 0);
        CHECK(strcmp(r.order[1], "low") == 0);
    }

    /* 无启用源：合法空路由 */
    np_x3_sources_init(&ss);
    np_x3_source_set_enabled(&ss, "skillhub", false);
    CHECK(np_x3_route(&ss, &sig, &r));
    CHECK(r.order_n == 0);

    /* 中文任务无英文 token → 回退 failure 的 token */
    np_x3_sources_init(&ss);
    sig_init(&sig, "反编译龙芯程序", "need Ghidra backend for loongarch");
    CHECK(np_x3_route(&ss, &sig, &r));
    CHECK(strstr(r.query, "Ghidra") != NULL);

    /* 全中文无 token → 拒绝 */
    sig_init(&sig, "反编译龙芯程序", "缺少工具");
    memset(&keep, 0x5A, sizeof keep);
    r = keep;
    CHECK(!np_x3_route(&ss, &sig, &r));
    CHECK(memcmp(&r, &keep, sizeof r) == 0);
    CHECK(!np_x3_route(NULL, &sig, &r));
    CHECK(!np_x3_route(&ss, NULL, &r));
    CHECK(!np_x3_route(&ss, &sig, NULL));
}

/* ------------------------------------------------- 搜索 -- */
static void test_search(void)
{
    np_x3_sources_t ss;
    np_gd_signal_t sig;
    np_x3_source_t s;
    np_skill_search_hit_t hits[NP_X3_HITS_MAX], keep_h[NP_X3_HITS_MAX];
    np_x3_audit_t audit, keep_a;
    int total = -1;
    const char *json =
        "{\"total_count\":2,\"items\":["
        "{\"name\":\"skill-ghidra\",\"html_url\":\"https://hub.example/s/ghidra\","
        "\"sha256\":\"" SHA64 "\"},"
        "{\"name\":\"skill-rizin\",\"html_url\":\"https://hub.example/s/rizin\","
        "\"sha256\":\"" SHA64 "\"}]}";

    np_x3_sources_init(&ss);
    sig_init(&sig, "Decompile LoongArch functions", "need backend");
    memset(&s, 0, sizeof s);
    snprintf(s.name, sizeof s.name, "hub");
    s.kind = NP_X3_SRC_SKILLHUB;
    snprintf(s.endpoint, sizeof s.endpoint, "https://hub.example/api?q={query}");
    snprintf(s.domain_allow, sizeof s.domain_allow, "hub.example");
    snprintf(s.auth_ref, sizeof s.auth_ref, "-");
    s.enabled = true; s.priority = 90; s.timeout_sec = 5;
    CHECK(np_x3_source_add(&ss, &s));

    /* 无 transport：拒绝且不触碰输出 */
    memset(hits, 0x5A, sizeof hits);
    memset(&audit, 0x5A, sizeof audit);
    memcpy(keep_h, hits, sizeof hits); keep_a = audit;
    CHECK(np_x3_search(&ss, &sig, NULL, NULL, (void *)json, hits, 4,
                       &total, &audit) == NP_X3_ERR_NO_TRANSPORT);
    CHECK(memcmp(hits, keep_h, sizeof hits) == 0);
    CHECK(memcmp(&audit, &keep_a, sizeof audit) == 0);

    /* 正常解析：两条命中，字段完整 */
    memset(&audit, 0, sizeof audit);
    CHECK(np_x3_search(&ss, &sig, fetch_ok, secret_env, (void *)json,
                       hits, 4, &total, &audit) == NP_X3_OK);
    CHECK(audit.hits == 2 && audit.attempts == 1);
    CHECK(strcmp(audit.source, "hub") == 0);
    CHECK(strstr(audit.url, "hub.example/api?q=skill+") != NULL);
    CHECK(strcmp(hits[0].source, "hub") == 0);
    CHECK(strcmp(hits[0].result_name, "skill-ghidra") == 0);
    CHECK(strcmp(hits[0].result_url, "https://hub.example/s/ghidra") == 0);
    CHECK(strlen(hits[0].result_sha256) == 64);
    CHECK(hits[0].score >= 1.0);
    CHECK(strcmp(hits[0].query, "skill+Decompile+LoongArch+functions") == 0);

    /* 无 sha256 → 整条拒绝（红线） */
    {
        const char *bad_json =
            "{\"items\":[{\"name\":\"nohash\",\"html_url\":\"https://hub.example/x\"}]}";
        memset(&audit, 0, sizeof audit);
        CHECK(np_x3_search(&ss, &sig, fetch_ok, secret_env, (void *)bad_json,
                           hits, 4, &total, &audit) == NP_X3_ERR_PARSE);
        CHECK(audit.rejected >= 1 && audit.hits == 0);  /* hub 命中被拒，内置源空白名单也被挡 */
    }
    /* 域名不匹配 → 源层门禁（不调用 fetch） */
    {
        np_x3_sources_t s2 = ss;
        snprintf(s2.it[s2.n - 1].domain_allow,
                 sizeof s2.it[s2.n - 1].domain_allow, "evil.example");
        memset(&audit, 0, sizeof audit);
        CHECK(np_x3_search(&s2, &sig, fetch_ok, secret_env, (void *)json,
                           hits, 4, &total, &audit) == NP_X3_ERR_BLOCKED);
        CHECK(audit.attempts == 0 && audit.rejected >= 1);
    }
    /* 首源失败 → 下一源接手（fallback） */
    {
        np_x3_sources_t s3 = ss;
        np_x3_source_t alt = s;
        snprintf(alt.name, sizeof alt.name, "alternate");
        snprintf(alt.endpoint, sizeof alt.endpoint,
                 "https://hub.example/alt?q={query}");
        alt.priority = 95;
        CHECK(np_x3_source_add(&s3, &alt));
        memset(&audit, 0, sizeof audit);
        CHECK(np_x3_search(&s3, &sig, fetch_fail, NULL, (void *)json,
                           hits, 4, &total, &audit) == NP_X3_ERR_SOURCE);
        CHECK(audit.attempts == 2);         /* 两源都尝试了 */
    }
    /* cap=1：只收一条 */
    memset(&audit, 0, sizeof audit);
    CHECK(np_x3_search(&ss, &sig, fetch_ok, secret_env, (void *)json,
                       hits, 1, &total, &audit) == NP_X3_OK);
    CHECK(audit.hits == 1);

    /* 参数拒绝 */
    CHECK(np_x3_search(NULL, &sig, fetch_ok, NULL, (void *)json,
                       hits, 4, NULL, &audit) == NP_X3_ERR_CONFIG);
    CHECK(np_x3_search(&ss, NULL, fetch_ok, NULL, (void *)json,
                       hits, 4, NULL, &audit) == NP_X3_ERR_CONFIG);
    CHECK(np_x3_search(&ss, &sig, fetch_ok, NULL, (void *)json,
                       NULL, 4, NULL, &audit) == NP_X3_ERR_CONFIG);
    CHECK(np_x3_search(&ss, &sig, fetch_ok, NULL, (void *)json,
                       hits, 0, NULL, &audit) == NP_X3_ERR_CONFIG);
    sig_init(&sig, "反编译", "缺工具");
    CHECK(np_x3_search(&ss, &sig, fetch_ok, NULL, (void *)json,
                       hits, 4, NULL, &audit) == NP_X3_ERR_QUERY);
}

/* ------------------------------------------------- 审计与序列化 -- */
static void test_audit_io(void)
{
    np_x3_audit_t a;
    char buf[NP_X3_AUDIT_CAP];
    memset(&a, 0, sizeof a);
    snprintf(a.source, sizeof a.source, "hub");
    snprintf(a.query, sizeof a.query, "skill+decompile");
    snprintf(a.url, sizeof a.url, "https://hub.example/api?q=skill+decompile");
    a.attempts = 2; a.rejected = 1; a.hits = 3; a.status = 200;

    CHECK(np_x3_audit_render(&a, buf, sizeof buf));
    CHECK(strstr(buf, "hub") != NULL);
    CHECK(strstr(buf, "尝试 2") != NULL);
    CHECK(strstr(buf, "拒绝 1") != NULL);
    CHECK(strstr(buf, "命中 3") != NULL);
    CHECK(strstr(buf, "状态 200") != NULL);
    CHECK(!np_x3_audit_render(&a, buf, 8));
    CHECK(buf[0] == '\0');
    CHECK(!np_x3_audit_render(NULL, buf, sizeof buf));
    CHECK(!np_x3_audit_render(&a, NULL, sizeof buf));

    {
        np_x3_sources_t ss, r;
        np_x3_source_t s;
        np_x3_sources_init(&ss);
        np_x3_source_set_enabled(&ss, "github", true);
        memset(&s, 0, sizeof s);
        snprintf(s.name, sizeof s.name, "custom-mirror");
        s.kind = NP_X3_SRC_CUSTOM;
        snprintf(s.endpoint, sizeof s.endpoint, "https://m.example/q={query}");
        snprintf(s.domain_allow, sizeof s.domain_allow, "m.example,.mirror.example");
        snprintf(s.auth_ref, sizeof s.auth_ref, "env:MIRROR");
        s.enabled = true; s.priority = 70; s.timeout_sec = 12;
        CHECK(np_x3_source_add(&ss, &s));
        CHECK(np_x3_sources_save(&ss, buf, sizeof buf));
        CHECK(strstr(buf, "custom-mirror|4|") != NULL);
        CHECK(strstr(buf, "m.example,.mirror.example") != NULL);
        CHECK(strstr(buf, "|1|70|12") != NULL);
        memset(&r, 0, sizeof r);
        CHECK(np_x3_sources_load(&r, buf));
        CHECK(r.n == 4 && strcmp(r.it[3].name, "custom-mirror") == 0);
        CHECK(r.it[3].kind == NP_X3_SRC_CUSTOM && r.it[3].enabled);
        CHECK(r.it[3].priority == 70 && r.it[3].timeout_sec == 12);
        CHECK(strcmp(r.it[3].auth_ref, "env:MIRROR") == 0);
        CHECK(!np_x3_sources_save(&ss, buf, 4));
        CHECK(buf[0] == '\0');

        /* 损坏输入整体拒绝，目标不变 */
        memset(&r, 0x5A, sizeof r);
        {
            np_x3_sources_t snapshot = r;
            const char *bad[] = {
                "", "skillhub|1|https://x/?q={query}|x.example|-|1|60|8|extra",
                "skillhub|9|https://x/?q={query}|x.example|-|1|60|8",
                "skillhub|1|https://x/noquery|x.example|-|1|60|8",
                "skillhub|1|https://x/?q={query}|x.example|-|2|60|8",
                "skillhub|1|https://x/?q={query}|x.example|-|1|101|8",
                "skillhub|1|https://x/?q={query}|x.example|-|1|60|0",
                "skillhub|1|https://x/?q={query}|x.example|-|1|-1|8",
                "skillhub|1|https://x/?q={query}|x.example|-|1|60|x",
                "skillhub|1|https://x/?q={query}|x.example|-|1|60|8;"
            };
            size_t i;
            for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
                CHECK(!np_x3_sources_load(&r, bad[i]));
                CHECK(memcmp(&r, &snapshot, sizeof r) == 0);
            }
        }
        CHECK(!np_x3_sources_load(&r, NULL));
        CHECK(!np_x3_sources_load(NULL, "x"));
    }
}

int main(void)
{
    test_sources();
    test_route();
    test_search();
    test_audit_io();
    printf("test_skillsearch: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
