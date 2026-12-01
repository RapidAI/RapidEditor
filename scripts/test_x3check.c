/* test_x3check.c - unit tests for the X3 source configuration checklist. */
#include "np_x3check.h"
#include <stdio.h>
#include <string.h>

static int checks = 0, failed = 0;
#define CHECK(x) do { checks++; if (!(x)) { \
    failed++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); } } while (0)

static np_x3_source_t mk(const char *endpoint, const char *allow,
                         const char *auth, bool enabled)
{
    np_x3_source_t s;
    memset(&s, 0, sizeof s);
    snprintf(s.name, sizeof s.name, "custom-src");
    s.kind = NP_X3_SRC_CUSTOM;
    snprintf(s.endpoint, sizeof s.endpoint, "%s", endpoint);
    snprintf(s.domain_allow, sizeof s.domain_allow, "%s", allow);
    snprintf(s.auth_ref, sizeof s.auth_ref, "%s", auth);
    s.enabled = enabled;
    s.priority = 50;
    s.timeout_sec = 10;
    return s;
}

static const np_x3c_item_t *find(const np_x3c_report_t *r, const char *item)
{
    for (int i = 0; i < r->n; i++)
        if (strcmp(r->items[i].item, item) == 0) return &r->items[i];
    return NULL;
}

static void t_good_source(void)
{
    np_x3_source_t s = mk("https://api.example.com/search?q={query}",
                          "api.example.com", "env:MY_SEARCH_TOKEN", true);
    np_x3c_report_t r;
    np_x3c_check_source(&s, &r);
    CHECK(r.ready);
    CHECK(r.n == 6);
    CHECK(find(&r, "endpoint 模板")->ok);
    CHECK(find(&r, "endpoint 地址")->ok);
    CHECK(strstr(find(&r, "endpoint 地址")->detail, "api.example.com") != NULL);
    CHECK(find(&r, "域名白名单同源")->ok);
    CHECK(find(&r, "密钥引用")->ok);
    CHECK(find(&r, "超时与优先级")->ok);
    CHECK(find(&r, "启用状态")->ok);
}

static void t_endpoint_checks(void)
{
    np_x3c_report_t r;
    np_x3_source_t s;

    s = mk("", "api.example.com", "-", false);
    np_x3c_check_source(&s, &r);
    CHECK(!r.ready);
    CHECK(find(&r, "endpoint 模板")->sev == NP_X3C_BLOCK);
    CHECK(strstr(find(&r, "endpoint 模板")->detail, "{query}") != NULL);
    CHECK(find(&r, "endpoint 地址") == NULL);   /* empty endpoint skips */

    s = mk("https://api.example.com/search", "api.example.com", "-", false);
    np_x3c_check_source(&s, &r);
    CHECK(!r.ready);
    CHECK(find(&r, "endpoint 模板")->sev == NP_X3C_BLOCK);

    s = mk("api.example.com/search?q={query}", "api.example.com", "-", false);
    np_x3c_check_source(&s, &r);
    CHECK(!r.ready);
    CHECK(find(&r, "endpoint 地址")->sev == NP_X3C_BLOCK);

    s = mk("ftp://api.example.com/search?q={query}", "api.example.com",
           "-", false);
    np_x3c_check_source(&s, &r);
    CHECK(!r.ready);
    CHECK(find(&r, "endpoint 地址")->sev == NP_X3C_BLOCK);

    s = mk("https://api .example.com/search?q={query}", "api.example.com",
           "-", false);
    np_x3c_check_source(&s, &r);
    CHECK(!r.ready);
    CHECK(find(&r, "endpoint 地址")->sev == NP_X3C_BLOCK);

    /* port stripped from host report */
    s = mk("https://api.example.com:8443/search?q={query}",
           "api.example.com", "-", false);
    np_x3c_check_source(&s, &r);
    CHECK(strstr(find(&r, "endpoint 地址")->detail, "api.example.com") != NULL);
    CHECK(strstr(find(&r, "endpoint 地址")->detail, "8443") == NULL);
}

static void t_domain_checks(void)
{
    np_x3c_report_t r;
    np_x3_source_t s;

    s = mk("https://api.example.com/search?q={query}", "", "-", false);
    np_x3c_check_source(&s, &r);
    CHECK(!r.ready);
    CHECK(find(&r, "域名白名单")->sev == NP_X3C_BLOCK);
    CHECK(strstr(find(&r, "域名白名单")->detail, "fail-closed") != NULL ||
          strstr(find(&r, "域名白名单")->detail, "api.example.com") != NULL);

    /* host not covered by allow list -> guaranteed rejection */
    s = mk("https://api.example.com/search?q={query}",
           "search.internal", "-", false);
    np_x3c_check_source(&s, &r);
    CHECK(!r.ready);
    CHECK(find(&r, "域名白名单同源")->sev == NP_X3C_BLOCK);
    CHECK(strstr(find(&r, "域名白名单同源")->detail, "api.example.com") != NULL);

    /* X3 allow semantics: leading "." = suffix match, else exact host */
    s = mk("https://api.example.com/search?q={query}",
           ".example.com", "-", false);
    np_x3c_check_source(&s, &r);
    CHECK(find(&r, "域名白名单同源")->sev == NP_X3C_PASS);
    CHECK(r.ready);

    s = mk("https://api.example.com/search?q={query}",
           "api.example.com", "-", false);
    np_x3c_check_source(&s, &r);
    CHECK(find(&r, "域名白名单同源")->sev == NP_X3C_PASS);
}

static void t_secret_checks(void)
{
    np_x3c_report_t r;
    np_x3_source_t s;

    s = mk("https://api.example.com/search?q={query}", "api.example.com",
           "sk-proj-aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", false);
    np_x3c_check_source(&s, &r);
    CHECK(!r.ready);
    CHECK(find(&r, "密钥引用")->sev == NP_X3C_BLOCK);
    /* never echo the suspicious value */
    CHECK(strstr(find(&r, "密钥引用")->detail, "sk-proj") == NULL);

    s = mk("https://api.example.com/search?q={query}", "api.example.com",
           "MY_SEARCH_TOKEN", false);
    np_x3c_check_source(&s, &r);
    CHECK(find(&r, "密钥引用")->sev == NP_X3C_WARN);
    CHECK(strstr(find(&r, "密钥引用")->detail, "env:") != NULL);

    s = mk("https://api.example.com/search?q={query}", "api.example.com",
           "-", false);
    np_x3c_check_source(&s, &r);
    CHECK(find(&r, "密钥引用")->ok);
}

static void t_range_and_state(void)
{
    np_x3c_report_t r;
    np_x3_source_t s;

    s = mk("https://api.example.com/search?q={query}", "api.example.com",
           "-", false);
    s.timeout_sec = 0;
    s.priority = 200;
    np_x3c_check_source(&s, &r);
    CHECK(find(&r, "超时与优先级")->sev == NP_X3C_WARN);
    CHECK(r.ready);                             /* warn does not block */

    s.timeout_sec = 10; s.priority = 50;
    np_x3c_check_source(&s, &r);
    CHECK(find(&r, "超时与优先级")->ok);

    /* enabled + empty auth_ref blocks */
    s.enabled = true;
    snprintf(s.auth_ref, sizeof s.auth_ref, "%s", "");
    np_x3c_check_source(&s, &r);
    CHECK(!r.ready);
    CHECK(find(&r, "启用状态")->sev == NP_X3C_BLOCK);

    /* disabled source never blocks on credentials */
    s.enabled = false;
    np_x3c_check_source(&s, &r);
    CHECK(find(&r, "启用状态")->ok);
    CHECK(strstr(find(&r, "启用状态")->detail, "停用") != NULL);
}

static void t_render_and_args(void)
{
    np_x3_source_t s = mk("https://api.example.com/search?q={query}",
                          "api.example.com", "env:MY_SEARCH_TOKEN", true);
    np_x3c_report_t r;
    char buf[2048];
    char tiny[24];

    np_x3c_check_source(&s, &r);
    CHECK(np_x3c_render(&r, buf, sizeof buf));
    CHECK(strstr(buf, "✔") != NULL);
    CHECK(strstr(buf, "PASS") == NULL);         /* glyphs, not names */

    CHECK(!np_x3c_render(&r, tiny, sizeof tiny));   /* too small */
    CHECK(tiny[0] == '\0');                         /* out untouched */

    CHECK(strcmp(np_x3c_sev_name(NP_X3C_PASS), "PASS") == 0);
    CHECK(strcmp(np_x3c_sev_name(NP_X3C_WARN), "WARN") == 0);
    CHECK(strcmp(np_x3c_sev_name(NP_X3C_BLOCK), "BLOCK") == 0);
    CHECK(strcmp(np_x3c_sev_name((np_x3c_sev_t)99), "?") == 0);

    /* NULL source -> safe report with a BLOCK item */
    np_x3c_check_source(NULL, &r);
    CHECK(!r.ready && r.n == 1);

    /* source untouched by the check */
    {
        np_x3_source_t before = s;
        np_x3c_check_source(&s, &r);
        CHECK(memcmp(&before, &s, sizeof s) == 0);
    }
}

int main(void)
{
    t_good_source();
    t_endpoint_checks();
    t_domain_checks();
    t_secret_checks();
    t_range_and_state();
    t_render_and_args();

    printf("test_x3check: %d checks, %d failures\n", checks, failed);
    return failed ? 1 : 0;
}
