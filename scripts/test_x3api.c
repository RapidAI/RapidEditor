/* test_x3api.c — X3 真实 API 适配层单测。
 * 覆盖：成功解析与 Bearer 密钥注入、缺凭据、401/403、429、5xx、其他非 2xx、
 * 3xx 不跟随、超长响应体、服务端 error 脱敏、域名/sha256 门禁、fallback、
 * 命中数上限与参数守卫。runIn = repo（无网络、无文件 IO）。
 */
#include "np_x3api.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks = 0, fails = 0;
#define CHECK(x) do { ++checks; if (!(x)) { \
    printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); ++fails; } } while (0)

#define SHA64 "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
#define GOOD_JSON \
    "{\"total_count\":2,\"items\":[" \
    "{\"name\":\"skill-ghidra\",\"html_url\":\"https://hub.example/s/ghidra\"," \
    "\"sha256\":\"" SHA64 "\"}," \
    "{\"name\":\"skill-rizin\",\"html_url\":\"https://hub.example/s/rizin\"," \
    "\"sha256\":\"" SHA64 "\"}]}"
#define GOOD_JSON_TWO \
    "{\"items\":[{\"name\":\"skill-two\",\"html_url\":\"https://two.example/s/two\"," \
    "\"sha256\":\"" SHA64 "\"}]}"

typedef struct {
    int  status;
    const char *body;
    int  calls;
    int  resolves;
    int  big;
    int  throttle_one;
    const char *key;
    char secret[NP_X3_API_SECRET_CAP];
    char url[512];
    int  timeout;
} tctx;

static void sig_init(np_gd_signal_t *s)
{
    memset(s, 0, sizeof *s);
    snprintf(s->task, sizeof s->task, "Decompile LoongArch functions");
    snprintf(s->failure, sizeof s->failure, "need backend");
}

static char *tx(const char *url, const char *method, const char *secret,
                int timeout, void *user, int *status)
{
    tctx *c = (tctx *)user;
    char *p;
    size_t n;
    (void)method;
    c->calls++;
    snprintf(c->url, sizeof c->url, "%s", url);
    c->timeout = timeout;
    if (secret) snprintf(c->secret, sizeof c->secret, "%s", secret);
    else c->secret[0] = '\0';
    if (status) {
        *status = c->status;
        if (c->throttle_one && strstr(url, "one.example")) *status = 429;
    }
    if (c->big) {
        p = (char *)malloc(NP_X3_API_BODY_MAX + 8);
        if (!p) return NULL;
        memset(p, 'x', NP_X3_API_BODY_MAX + 7);
        p[NP_X3_API_BODY_MAX + 7] = '\0';
        return p;
    }
    if (!c->body) return NULL;
    n = strlen(c->body);
    p = (char *)malloc(n + 1);
    if (p) memcpy(p, c->body, n + 1);
    return p;
}

static const char *res(const char *ref, void *user)
{
    tctx *c = (tctx *)user;
    (void)ref;
    c->resolves++;
    return c->key;
}

static void setup(np_x3_sources_t *ss, const char *host,
                  const char *auth, int priority)
{
    np_x3_source_t s;
    np_x3_sources_init(ss);
    (void)np_x3_source_set_enabled(ss, "skillhub", false);
    (void)np_x3_source_set_enabled(ss, "github", false);
    (void)np_x3_source_set_enabled(ss, "enterprise-mirror", false);
    memset(&s, 0, sizeof s);
    snprintf(s.name, sizeof s.name, "hub-%s", host);
    s.kind = NP_X3_SRC_SKILLHUB;
    snprintf(s.endpoint, sizeof s.endpoint, "https://%s/api?q={query}", host);
    snprintf(s.domain_allow, sizeof s.domain_allow, "%s", host);
    snprintf(s.auth_ref, sizeof s.auth_ref, "%s", auth);
    s.enabled = true; s.priority = priority; s.timeout_sec = 5;
    CHECK(np_x3_source_add(ss, &s));
}

static void test_status_names(void)
{
    np_x3_api_status_t all[] = {
        NP_X3_API_OK, NP_X3_API_ERR_ARG, NP_X3_API_ERR_NO_TRANSPORT,
        NP_X3_API_ERR_NO_SECRET, NP_X3_API_ERR_AUTH, NP_X3_API_ERR_RATE_LIMIT,
        NP_X3_API_ERR_UPSTREAM, NP_X3_API_ERR_HTTP,
        NP_X3_API_ERR_BODY_TOO_BIG, NP_X3_API_ERR_API_ERROR,
        NP_X3_API_ERR_BLOCKED, NP_X3_API_ERR_SEARCH, NP_X3_API_ERR_NO_HITS
    };
    for (unsigned i = 0; i < sizeof all / sizeof all[0]; i++) {
        const char *n = np_x3_api_status_name(all[i]);
        CHECK(n && n[0]);
    }
    CHECK(strcmp(np_x3_api_status_name((np_x3_api_status_t)999),
                 "未知状态") == 0);
}

static void test_success_and_args(void)
{
    np_x3_sources_t ss;
    np_gd_signal_t sig;
    np_skill_search_hit_t hits[NP_X3_HITS_MAX];
    np_x3_api_result_t r;
    tctx c;

    sig_init(&sig);
    setup(&ss, "hub.example", "env:X3_TOKEN", 90);
    memset(&c, 0, sizeof c);
    c.status = 200; c.body = GOOD_JSON; c.key = "mock-token";

    memset(hits, 0x5A, sizeof hits);
    CHECK(np_x3_api_search(&ss, &sig, tx, res, &c,
                           hits, NP_X3_HITS_MAX, &r) == NP_X3_API_OK);
    CHECK(r.status == NP_X3_API_OK && r.hits == 2);
    CHECK(r.http_status == 200 && c.calls == 1 && c.resolves == 1);
    CHECK(strcmp(c.secret, "Bearer mock-token") == 0);
    CHECK(c.timeout == 5 && strstr(c.url, "hub.example/api?q=skill+") != NULL);
    CHECK(strcmp(hits[0].result_name, "skill-ghidra") == 0);
    CHECK(strcmp(hits[0].source, "hub-hub.example") == 0);
    CHECK(r.audit.attempts == 1 && r.audit.hits == 2);
    CHECK(r.summary[0] && r.error[0] == '\0');

    /* 上限 1：只产出 1 条，审计仍显示 1 */
    memset(hits, 0, sizeof hits);
    CHECK(np_x3_api_search(&ss, &sig, tx, res, &c, hits, 1, &r)
          == NP_X3_API_OK);
    CHECK(r.hits == 1 && hits[1].result_name[0] == '\0');

    /* 参数守卫 */
    memset(&r, 0x5A, sizeof r);
    CHECK(np_x3_api_search(NULL, &sig, tx, res, &c, hits, 4, &r)
          == NP_X3_API_ERR_ARG);
    CHECK(r.status == NP_X3_API_ERR_ARG && r.error[0] == '\0');
    CHECK(np_x3_api_search(&ss, NULL, tx, res, &c, hits, 4, &r)
          == NP_X3_API_ERR_ARG);
    CHECK(np_x3_api_search(&ss, &sig, tx, res, &c, NULL, 4, &r)
          == NP_X3_API_ERR_ARG);
    CHECK(np_x3_api_search(&ss, &sig, tx, res, &c, hits, 0, &r)
          == NP_X3_API_ERR_ARG);
    CHECK(np_x3_api_search(&ss, &sig, NULL, res, &c, hits, 4, &r)
          == NP_X3_API_ERR_NO_TRANSPORT);
    CHECK(np_x3_api_search(&ss, &sig, tx, res, &c, hits, 4, NULL)
          == NP_X3_API_ERR_ARG);
}

static void test_secret_gate(void)
{
    np_x3_sources_t ss;
    np_gd_signal_t sig;
    np_skill_search_hit_t hits[NP_X3_HITS_MAX];
    np_x3_api_result_t r;
    tctx c;

    sig_init(&sig);
    setup(&ss, "hub.example", "env:X3_TOKEN", 90);

    /* 声明了凭据但 resolver 返回空 → 不发请求 */
    memset(&c, 0, sizeof c);
    c.status = 200; c.body = GOOD_JSON; c.key = NULL;
    memset(hits, 0x5A, sizeof hits);
    CHECK(np_x3_api_search(&ss, &sig, tx, res, &c,
                           hits, 4, &r) == NP_X3_API_ERR_NO_SECRET);
    CHECK(c.calls == 0 && r.audit.attempts == 0);
    CHECK(strstr(r.error, "凭据为空") != NULL);
    CHECK(hits[0].source[0] == 0x5A);   /* 失败不触碰 hits */

    /* resolver 缺失同样拒绝 */
    memset(&c, 0, sizeof c);
    c.status = 200; c.body = GOOD_JSON; c.key = "mock-token";
    CHECK(np_x3_api_search(&ss, &sig, tx, NULL, &c,
                           hits, 4, &r) == NP_X3_API_ERR_NO_SECRET);
    CHECK(c.calls == 0);

    /* "-" 源不需要密钥，仍可正常请求 */
    setup(&ss, "hub.example", "-", 90);
    CHECK(np_x3_api_search(&ss, &sig, tx, NULL, &c,
                           hits, 4, &r) == NP_X3_API_OK);
    CHECK(c.calls == 1 && c.secret[0] == '\0' && c.resolves == 0);
}

static void test_blocked_vs_worst(void)
{
    np_x3_sources_t ss;
    np_gd_signal_t sig;
    np_skill_search_hit_t hits[NP_X3_HITS_MAX];
    np_x3_api_result_t r;
    tctx c;

    /* 内置占位源（skillhub，空白名单，默认启用）保持不动，真实源缺凭据：
     * 终态必须报 NO_SECRET（真实源级错误），不得被占位源的域名门禁拒绝
     * 计入 rejected 后误标成 BLOCKED。 */
    sig_init(&sig);
    setup(&ss, "hub.example", "env:X3_TOKEN", 90);
    (void)np_x3_source_set_enabled(&ss, "skillhub", true);   /* 恢复默认占位源 */
    memset(&c, 0, sizeof c);
    c.status = 200; c.body = GOOD_JSON; c.key = NULL;
    CHECK(np_x3_api_search(&ss, &sig, tx, res, &c,
                           hits, 4, &r) == NP_X3_API_ERR_NO_SECRET);
    CHECK(strstr(r.error, "凭据为空") != NULL);
    CHECK(r.audit.rejected >= 1);        /* 占位源贡献 rejected，但不改变终态 */

    /* 同配置但凭据可用 → 正常命中，不受占位源影响 */
    memset(&c, 0, sizeof c);
    c.status = 200; c.body = GOOD_JSON; c.key = "mock-token";
    CHECK(np_x3_api_search(&ss, &sig, tx, res, &c,
                           hits, 4, &r) == NP_X3_API_OK);
    CHECK(r.hits == 2);                  /* GOOD_JSON 含 2 命中；占位源不影响 */
}

static void test_http_and_body(void)
{
    np_x3_sources_t ss;
    np_gd_signal_t sig;
    np_skill_search_hit_t hits[NP_X3_HITS_MAX];
    np_x3_api_result_t r;
    tctx c;
    int i;
    struct { int code; np_x3_api_status_t want; } cases[] = {
        {401, NP_X3_API_ERR_AUTH}, {403, NP_X3_API_ERR_AUTH},
        {429, NP_X3_API_ERR_RATE_LIMIT}, {503, NP_X3_API_ERR_UPSTREAM},
        {404, NP_X3_API_ERR_HTTP}, {302, NP_X3_API_ERR_HTTP}
    };

    sig_init(&sig);
    setup(&ss, "hub.example", "-", 90);
    for (i = 0; i < (int)(sizeof cases / sizeof cases[0]); i++) {
        memset(&c, 0, sizeof c);
        c.status = cases[i].code; c.body = GOOD_JSON;
        CHECK(np_x3_api_search(&ss, &sig, tx, NULL, &c, hits, 4, &r)
              == cases[i].want);
        CHECK(c.calls == 1 && r.http_status == cases[i].code);
        CHECK(strstr(r.error, "HTTP") != NULL);
        CHECK(r.hits == 0);
    }

    /* 超长响应体 */
    memset(&c, 0, sizeof c);
    c.status = 200; c.big = 1;
    CHECK(np_x3_api_search(&ss, &sig, tx, NULL, &c, hits, 4, &r)
          == NP_X3_API_ERR_BODY_TOO_BIG);
    CHECK(strstr(r.error, "超限") != NULL);

    /* 服务端 error 对象：脱敏且不带密钥 */
    setup(&ss, "hub.example", "env:X3_TOKEN", 90);
    memset(&c, 0, sizeof c);
    c.status = 200;
    c.body = "{\"error\":{\"message\":\"bad token mock-token\"}}";
    c.key = "mock-token";
    CHECK(np_x3_api_search(&ss, &sig, tx, res, &c, hits, 4, &r)
          == NP_X3_API_ERR_API_ERROR);
    CHECK(strstr(r.error, "bad token") != NULL);
    CHECK(strstr(r.error, "mock-token") == NULL);
}

static void test_gates_and_fallback(void)
{
    np_x3_sources_t ss;
    np_gd_signal_t sig;
    np_skill_search_hit_t hits[NP_X3_HITS_MAX];
    np_x3_api_result_t r;
    tctx c;
    const char *nohash =
        "{\"items\":[{\"name\":\"nohash\",\"html_url\":\"https://hub.example/x\"}]}";

    sig_init(&sig);
    setup(&ss, "hub.example", "-", 90);

    /* 域名白名单不匹配 → 源层拒绝，transport 不被调用 */
    snprintf(ss.it[ss.n - 1].domain_allow,
             sizeof ss.it[ss.n - 1].domain_allow, "evil.example");
    memset(&c, 0, sizeof c);
    c.status = 200; c.body = GOOD_JSON;
    CHECK(np_x3_api_search(&ss, &sig, tx, NULL, &c, hits, 4, &r)
          == NP_X3_API_ERR_BLOCKED);
    CHECK(c.calls == 0 && r.audit.attempts == 0 && r.audit.rejected >= 1);

    /* 无 sha256 → 命中门禁拒绝 */
    setup(&ss, "hub.example", "-", 90);
    memset(&c, 0, sizeof c);
    c.status = 200; c.body = nohash;
    CHECK(np_x3_api_search(&ss, &sig, tx, NULL, &c, hits, 4, &r)
          == NP_X3_API_ERR_NO_HITS);
    CHECK(r.audit.rejected >= 1 && r.hits == 0);

    /* 首源限速 → 第二源接手 */
    setup(&ss, "one.example", "-", 90);
    {
        np_x3_source_t s;
        memset(&s, 0, sizeof s);
        snprintf(s.name, sizeof s.name, "two");
        s.kind = NP_X3_SRC_SKILLHUB;
        snprintf(s.endpoint, sizeof s.endpoint,
                 "https://two.example/api?q={query}");
        snprintf(s.domain_allow, sizeof s.domain_allow, "two.example");
        snprintf(s.auth_ref, sizeof s.auth_ref, "-");
        s.enabled = true; s.priority = 80; s.timeout_sec = 5;
        CHECK(np_x3_source_add(&ss, &s));
    }
    memset(&c, 0, sizeof c);
    c.status = 200; c.body = GOOD_JSON_TWO; c.throttle_one = 1;
    CHECK(np_x3_api_search(&ss, &sig, tx, NULL, &c, hits, 4, &r)
          == NP_X3_API_OK);
    CHECK(c.calls == 2 && r.audit.attempts == 2);
    CHECK(strstr(c.url, "two.example") != NULL);
    CHECK(r.error[0] == '\0');       /* 成功时清掉前序源的失败原因 */
}

int main(void)
{
    test_status_names();
    test_success_and_args();
    test_secret_gate();
    test_blocked_vs_worst();
    test_http_and_body();
    test_gates_and_fallback();
    printf("test_x3api: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
