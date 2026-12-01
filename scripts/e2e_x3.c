/* X3 real-network-stack E2E: np_x3_api_search -> np_net_get_json (WinHTTP)
 * -> local mock provider (scripts/mock_x3.py on 127.0.0.1:8765).
 * Requires a live local HTTP server; the scrub-key case reads the secret
 * from env X3_E2E_KEY (expected value sk-live-abc123, asserted by the
 * scrub check).  Run via scripts/run_e2e.ps1 which wires all of this up. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <crtdbg.h>
#include "np_x3api.h"
#include "np_net.h"

static HANDLE g_hlog = NULL;
static int alloc_hook(int type, void *data, size_t sz, long block,
                      void *ctx) {
    char line[64]; DWORD written = 0;
    (void)ctx; (void)data;
    if (type == _HOOK_ALLOC)
        wsprintfA(line, "alloc #%ld %lu %p\r\n", block, (unsigned long)sz, data);
    else if (type == _HOOK_FREE)
        wsprintfA(line, "free  #%ld %p\r\n", block, data);
    else if (type == _HOOK_REALLOC)
        wsprintfA(line, "realloc #%ld %lu\r\n", block, (unsigned long)sz);
    else return 1;
    if (g_hlog) WriteFile(g_hlog, line, lstrlenA(line), &written, NULL);
    return 1;   /* proceed */
}

static char *real_fetch(const char *url, const char *method, const char *secret,
                        int timeout_sec, void *user, int *status_out) {
    np_net_opts o; memset(&o, 0, sizeof o);
    (void)method; (void)user;
    o.timeout_sec = timeout_sec > 0 ? timeout_sec : 8;
    return np_net_get_json(url, secret, &o, status_out);
}

static const char *env_resolve(const char *ref, void *user) {
    (void)user;
    if (ref && strncmp(ref, "env:", 4) == 0 && ref[4]) return getenv(ref + 4);
    return NULL;
}

static int mk_source(np_x3_sources_t *ss, const char *tpl, const char *auth) {
    np_x3_source_t s; memset(&s, 0, sizeof s);
    snprintf(s.name, sizeof s.name, "mock");
    s.kind = NP_X3_SRC_CUSTOM;
    snprintf(s.endpoint, sizeof s.endpoint, "http://127.0.0.1:8765%s", tpl);
    snprintf(s.domain_allow, sizeof s.domain_allow, "127.0.0.1");
    snprintf(s.auth_ref, sizeof s.auth_ref, "%s", auth);
    s.enabled = true; s.priority = 90; s.timeout_sec = 3;
    if (!np_x3_source_add(ss, &s)) { printf("FAIL source_add %s\n", tpl); return -1; }
    return 0;
}

static void mk_sig(np_gd_signal_t *sig) {
    memset(sig, 0, sizeof sig);
    snprintf(sig->task, sizeof sig->task, "parse nginx access log rotate");
    snprintf(sig->failure, sizeof sig->failure, "tool missing on PATH");
}

static int run_case(const char *label, const char *tpl, const char *auth,
                    np_x3_api_status_t expect, int exp_hits, int exp_rej,
                    int exp_http, const char *err_must, const char *err_forbid)
{
    np_x3_sources_t ss; np_gd_signal_t sig;
    np_skill_search_hit_t hits[NP_X3_HITS_MAX];
    np_x3_api_result_t out;
    np_x3_api_status_t st;
    int fails = 0, i;

    np_x3_sources_init(&ss);
    if (mk_source(&ss, tpl, auth) != 0) return 1;
    mk_sig(&sig);
    memset(&out, 0, sizeof out);
    st = np_x3_api_search(&ss, &sig, real_fetch, env_resolve, NULL,
                          hits, NP_X3_HITS_MAX, &out);
    printf("%-14s -> %-14s http=%3d hits=%d rejected=%d attempts=%d",
           label, np_x3_api_status_name(st), out.http_status, out.hits,
           out.audit.rejected, out.audit.attempts);
    if (out.error[0]) printf(" err=\"%.60s\"", out.error);
    printf("\n");
    if (out.error[0]) printf(" err=\"%.60s\"", out.error);
    printf("\n");
    if (st != expect) { printf("  FAIL status, expect %s\n", np_x3_api_status_name(expect)); fails++; }
    if (out.hits != exp_hits) { printf("  FAIL hits=%d expect %d\n", out.hits, exp_hits); fails++; }
    if (out.audit.rejected != exp_rej) { printf("  FAIL rejected=%d expect %d\n", out.audit.rejected, exp_rej); fails++; }
    if (exp_http && out.http_status != exp_http) { printf("  FAIL http=%d expect %d\n", out.http_status, exp_http); fails++; }
    if (err_must && !strstr(out.error, err_must)) { printf("  FAIL err lacks \"%s\"\n", err_must); fails++; }
    if (err_forbid && strstr(out.error, err_forbid)) { printf("  FAIL err leaks \"%s\"\n", err_forbid); fails++; }
    if (expect == NP_X3_API_OK) {
        for (i = 0; i < out.hits; i++) {
            if (strcmp(hits[i].source, "mock")) { printf("  FAIL hit source\n"); fails++; }
            if (strlen(hits[i].result_sha256) != 64) { printf("  FAIL hit sha\n"); fails++; }
        }
    }
    return fails;
}

int main(int argc, char **argv)
{
    int fails = 0;
    const char *only = argc > 1 ? argv[1] : NULL;
    g_hlog = CreateFileA("heaptrace.log", GENERIC_WRITE, FILE_SHARE_READ,
                         NULL, CREATE_ALWAYS, 0, NULL);
    _CrtSetAllocHook(alloc_hook);
#define CASE(lbl, tpl, au, ex, eh, er, ehttp, em, ef)                      \
    do { if (!only || strcmp(only, lbl) == 0) {                             \
             fails += run_case(lbl, tpl, au, ex, eh, er, ehttp, em, ef);    \
             fflush(stdout);                                                \
             if (!_CrtCheckMemory())                                        \
                 printf("!!! heap corrupt after %s\n", lbl);                \
         } } while (0)

    puts("== X3 real-network-stack E2E (mock on 127.0.0.1:8765) ==");
    /* rejected=1 in failure cases = built-in placeholder source (skillhub,
     * empty whitelist, enabled by default) being gate-rejected after the
     * real source failed -- by-design fail-closed audit noise. */
    CASE("happy",        "/api/search?q={query}",   "-", NP_X3_API_OK, 1, 0, 200, NULL, NULL);
    CASE("gating",       "/api/reject?q={query}",   "-", NP_X3_API_OK, 1, 2, 200, NULL, NULL);
    CASE("empty",        "/api/empty?q={query}",    "-", NP_X3_API_ERR_NO_HITS, 0, 1, 200, NULL, NULL);
    CASE("401",          "/api/auth401?q={query}",  "-", NP_X3_API_ERR_AUTH, 0, 1, 401, NULL, NULL);
    CASE("429",          "/api/rate429?q={query}",  "-", NP_X3_API_ERR_RATE_LIMIT, 0, 1, 429, NULL, NULL);
    CASE("5xx",          "/api/upstream500?q={query}", "-", NP_X3_API_ERR_UPSTREAM, 0, 1, 500, NULL, NULL);
    CASE("no-secret",    "/api/search?q={query}",   "env:NO_SUCH_VAR_X3_E2E", NP_X3_API_ERR_NO_SECRET, 0, 1, 0, NULL, NULL);
    CASE("scrub-key",    "/api/errfield?q={query}", "env:X3_E2E_KEY", NP_X3_API_ERR_API_ERROR, 0, 1, 200, "invalid token", "sk-live-abc123");
    CASE("body-too-big", "/api/big?q={query}",      "-", NP_X3_API_ERR_BODY_TOO_BIG, 0, 1, 200, NULL, NULL);

    puts(fails ? "== E2E FAIL ==" : "== E2E ALL PASS ==");
    return fails ? 1 : 0;
}
