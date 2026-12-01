/* X3 real-network-stack E2E: np_x3_api_search -> np_net_get_json (WinHTTP)
 * -> provider (default: scripts/mock_x3.py on 127.0.0.1:8765).
 * X3_E2E_BASE overrides the provider origin (e.g. a published real
 * skillhub provider over HTTPS) - the domain allowlist is derived from
 * it.  The scrub-key case reads the secret from env X3_E2E_KEY (expected
 * value sk-live-abc123, asserted by the scrub check).  Run via
 * scripts/run_e2e.ps1 which wires all of this up. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <crtdbg.h>
#include "np_x3api.h"
#include "np_net.h"
#include "np_zip.h"
#include "np_skillmgr.h"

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

/* provider origin: env override for real-network runs, else local mock.
 * X3_E2E_BASE may carry a query suffix (e.g. "https://host/?sharecode=X"):
 * the suffix is re-attached to every request after the template's own
 * "?q={query}" (as &sharecode=...), while the allowlist host is derived
 * from the scheme+host part only. */
static char g_base[256] = "http://127.0.0.1:8765";
static char g_host[128] = "127.0.0.1";
static char g_qsuffix[192] = "";
static int g_real = 0;

static void init_base(void) {
    const char *b = getenv("X3_E2E_BASE");
    if (b && *b) {
        snprintf(g_base, sizeof g_base, "%s", b);
        size_t n = strlen(g_base);
        while (n && g_base[n - 1] == '/') g_base[--n] = 0;   /* no trailing / */
        char *q = strchr(g_base, '?');
        if (q) {
            snprintf(g_qsuffix, sizeof g_qsuffix, "&%s", q + 1);
            *q = 0;
        }
        if (!strncmp(g_base, "https://", 8)) g_real = 1;
        const char *rest = strstr(g_base, "://");
        rest = rest ? rest + 3 : g_base;
        const char *slash = strchr(rest, '/');
        size_t hn = slash ? (size_t)(slash - rest) : strlen(rest);
        if (hn >= sizeof g_host) hn = sizeof g_host - 1;
        memcpy(g_host, rest, hn); g_host[hn] = 0;
    }
}

static int mk_source(np_x3_sources_t *ss, const char *tpl, const char *auth) {
    np_x3_source_t s; memset(&s, 0, sizeof s);
    snprintf(s.name, sizeof s.name, "mock");
    s.kind = NP_X3_SRC_CUSTOM;
    snprintf(s.endpoint, sizeof s.endpoint, "%s%s%s", g_base, tpl, g_qsuffix);
    snprintf(s.domain_allow, sizeof s.domain_allow, "%s", g_host);
    snprintf(s.auth_ref, sizeof s.auth_ref, "%s", auth);
    s.enabled = true; s.priority = 90;
    s.timeout_sec = g_real ? 20 : 3;   /* TLS+公网往返比回环慢得多 */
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

/* End-to-end install: search hit -> download zip -> unzip -> np_skill_install
 * with the hit's sha256 (which the provider computes over SKILL.md, the exact
 * bytes np_skillmgr hashes on install).  Negative: a tampered SKILL.md must
 * fail the hash gate. */
static int run_install_case(void)
{
    np_x3_sources_t ss; np_gd_signal_t sig;
    np_skill_search_hit_t hits[NP_X3_HITS_MAX];
    np_x3_api_result_t out;
    int fails = 0;

    np_x3_sources_init(&ss);
    if (mk_source(&ss, "/api/search?q={query}", "-") != 0) return 1;
    mk_sig(&sig);
    memset(&out, 0, sizeof out);
    np_x3_api_status_t st = np_x3_api_search(&ss, &sig, real_fetch, env_resolve,
                                             NULL, hits, NP_X3_HITS_MAX, &out);
    if (st != NP_X3_API_OK || out.hits < 1) {
        printf("install-setup FAIL: %s\n", np_x3_api_status_name(st));
        return 1;
    }
    printf("install-setup  -> hit %s sha=%.16s... url=%s\n",
           hits[0].result_name, hits[0].result_sha256, hits[0].result_url);

    char tmp[512];
    { char t[512]; int n = GetTempPathA(512, t);
      if (n <= 0 || n >= 512) { printf("  FAIL temp path\n"); return 1; }
      snprintf(tmp, sizeof tmp, "%sx3_install_%d", t, (int)GetCurrentProcessId()); }
    CreateDirectoryA(tmp, NULL);
    char zip[512], unp[512], store[512];
    snprintf(zip, sizeof zip, "%s\\hit.pkg.zip", tmp);
    snprintf(unp, sizeof unp, "%s\\unpacked", tmp);
    snprintf(store, sizeof store, "%s\\store", tmp);
    CreateDirectoryA(unp, NULL); CreateDirectoryA(store, NULL);

    np_net_opts o; memset(&o, 0, sizeof o); o.timeout_sec = 15;
    if (!np_net_download(hits[0].result_url, zip, &o)) {
        printf("  FAIL download %s\n", hits[0].result_url); fails++; goto done;
    }
    char zerr[256];
    int nf = np_zip_extract(zip, unp, true, 8u << 20, 64, NULL, 0, zerr, sizeof zerr);
    if (nf <= 0) { printf("  FAIL unzip: %s\n", zerr); fails++; goto done; }

    np_skill_store_t *st_store = np_skill_store_open(store);
    if (!st_store) { printf("  FAIL store open\n"); fails++; goto done; }
    np_skill_t installed;
    np_skill_status_t ist = np_skill_install(st_store, unp, hits[0].result_url,
                                             hits[0].result_sha256, &installed);
    printf("install        -> %-14s name=%s ver=%s\n", np_skill_status_name(ist),
           ist == NP_SKILL_OK ? installed.name : "-",
           ist == NP_SKILL_OK ? installed.version : "-");
    if (ist != NP_SKILL_OK) { printf("  FAIL install\n"); fails++; }

    /* negative: tamper SKILL.md in a fresh copy -> hash gate must refuse */
    np_skill_store_t *st2 = np_skill_store_open(store);  /* dup install would
        hit EXISTS, so uninstall first, then tamper */
    (void)st2;
    np_skill_uninstall(st_store, installed.name);
    {
        char mf[512];
        snprintf(mf, sizeof mf, "%s\\SKILL.md", unp);
        FILE *f = fopen(mf, "ab");
        if (f) { fputs("\ntampered\n", f); fclose(f); }
        np_skill_status_t tst = np_skill_install(st_store, unp, hits[0].result_url,
                                                 hits[0].result_sha256, &installed);
        printf("tamper         -> %s\n", np_skill_status_name(tst));
        if (tst != NP_SKILL_ERR_HASH_MISMATCH) { printf("  FAIL tamper gate\n"); fails++; }
    }
    np_skill_store_close(st_store);
done:
    DeleteFileA(zip);
    return fails;
}

int main(int argc, char **argv)
{
    int fails = 0;
    const char *only = argc > 1 ? argv[1] : NULL;
    init_base();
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

    printf("== X3 real-network-stack E2E (provider: %s) ==\n", g_base);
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

    if (!only || strcmp(only, "install") == 0) {
        fails += run_install_case();
        fflush(stdout);
        if (!_CrtCheckMemory()) printf("!!! heap corrupt after install\n");
    }

    puts(fails ? "== E2E FAIL ==" : "== E2E ALL PASS ==");
    return fails ? 1 : 0;
}
