/* Batch 10: fail-closed tests for previously untested helper modules.
 * All network / install effects are injected; no real download is performed. */
#include "np_net.h"
#include "np_preview.h"
#include "np_synctex.h"
#include "np_templates_online.h"
#include "np_tinytex.h"
#include "np_updater.h"
#include "np_integrity.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#define SLEEP_MS(ms) Sleep(ms)
#else
#include <unistd.h>
#define SLEEP_MS(ms) usleep((ms) * 1000)
#endif

static int g_pass = 0, g_fail = 0;
#define CHECK(c) do { if (c) { ++g_pass; } else { \
    fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

static char g_release_json[4096];
static const char *g_template_json = "{\"items\":[]}";
static const char *g_download_data = "installer-bytes";
static bool g_download_fail = false;

/* ---- injected np_net transport --------------------------------------- */
char *np_net_fetch(const char *url, const np_net_opts *o) {
    (void)o;
    const char *json = NULL;
    if (strstr(url, "releases/latest")) json = g_release_json;
    else if (strstr(url, "search/repositories")) json = g_template_json;
    return json ? strdup(json) : NULL;
}
char *np_net_post_json(const char *url, const char *bearer, const char *body,
                       const np_net_opts *o, int *status_out) {
    (void)url; (void)bearer; (void)body; (void)o;
    if (status_out) *status_out = 0;
    return NULL;
}
char *np_net_get_json(const char *url, const char *bearer,
                      const np_net_opts *o, int *status_out) {
    (void)url; (void)bearer; (void)o;
    if (status_out) *status_out = 0;
    return NULL;
}
bool np_net_post_json_stream(const char *url, const char *bearer, const char *body,
                             const np_net_opts *o, int *status_out,
                             bool (*chunk_cb)(const char *, size_t, void *), void *user) {
    (void)url; (void)bearer; (void)body; (void)o; (void)chunk_cb; (void)user;
    if (status_out) *status_out = 0;
    return false;
}
bool np_net_download(const char *url, const char *dest, const np_net_opts *o) {
    (void)url;
    if (g_download_fail) return false;
    FILE *f = fopen(dest, "wb");
    if (!f) return false;
    fputs(g_download_data, f);
    fclose(f);
    if (o && o->progress) *o->progress = 100;
    return true;
}

/* ---- individual modules ---------------------------------------------- */
static void t_preview(void) {
    CHECK(np_preview_detect(NULL) == NP_PREVIEW_OFF);
    CHECK(np_preview_detect("notes") == NP_PREVIEW_OFF);
    CHECK(np_preview_detect("notes.md") == NP_PREVIEW_MARKDOWN);
    CHECK(np_preview_detect("paper.TEX") == NP_PREVIEW_LATEX);
    CHECK(np_preview_detect("book.pdf") == NP_PREVIEW_PDF);
    CHECK(np_preview_detect("index.HTML") == NP_PREVIEW_HTML);
    CHECK(np_preview_detect("payload.exe") == NP_PREVIEW_OFF);
}

static void t_synctex(void) {
    np_synctex *stx = np_synctex_load("definitely-missing-batch10.synctex");
    CHECK(stx == NULL);
    if (stx) np_synctex_free(stx);
}

static void t_templates(void) {
    np_online_template out[4];
    char err[128] = "";
    CHECK(np_online_curated(out, 0) == 0);
    CHECK(np_online_curated(out, 4) > 0);

    g_template_json = "{\"items\":[]}";
    CHECK(np_online_search("cv", out, 4, NULL, NULL, err, sizeof err) == 0);
    /* Malformed / non-GitHub payload: fail closed, never fabricate entries. */
    g_template_json = "not-a-json-object";
    CHECK(np_online_search("cv", out, 4, NULL, NULL, err, sizeof err) == -1);
}

static void t_tinytex(void) {
    volatile bool cancel = false;
    char err[128] = "";
    np_tinytex_opts o;
    memset(&o, 0, sizeof o);
    o.cancel = &cancel;
    o.err = err;
    o.err_cap = sizeof err;

    g_download_fail = true;
    CHECK(!np_tinytex_install(NULL, &o));
    CHECK(err[0] != 0);                 /* explicit error, not silent success */
    CHECK(np_tinytex_state() == 3);
    np_tinytex_reset();
    g_download_fail = false;
}

static void wait_check(void) {
    for (int i = 0; i < 500; ++i) {
        int st = np_updater_check_state();
        if (st != NP_UPD_RUNNING) return;
        SLEEP_MS(10);
    }
}
static void wait_download(void) {
    for (int i = 0; i < 500; ++i) {
        int st = np_updater_dl_state();
        if (st != NP_UPD_DL_RUNNING) return;
        SLEEP_MS(10);
    }
}

static void t_updater(void) {
    unsigned char digest[32];
    char hex[65];
    np_sha256(g_download_data, strlen(g_download_data), digest);
    np_sha256_hex(digest, hex);
#if defined(_WIN32)
    const char *asset = "RapidEditor-setup-windows-x64.exe";
#elif defined(__APPLE__)
    const char *asset = "RapidEditor-setup-macos.pkg";
#else
    const char *asset = "RapidEditor-x86_64.appimage";
#endif
    snprintf(g_release_json, sizeof g_release_json,
             "{\"tag_name\":\"v9.9.9\",\"assets\":[{"
             "\"name\":\"%s\","
             "\"browser_download_url\":\"https://example.invalid/installer\","
             "\"digest\":\"sha256:%s\"}]}",
             asset, hex);

    /* Valid release + verified download. */
    np_updater_start_check();
    wait_check();
    CHECK(np_updater_check_state() == NP_UPD_OK);
    CHECK(strcmp(np_updater_latest_tag(), "v9.9.9") == 0);
    CHECK(np_updater_asset_url()[0] != 0);
    CHECK(np_updater_dest_path()[0] != 0);
    g_download_fail = false;
    np_updater_start_download();
    wait_download();
    CHECK(np_updater_dl_state() == NP_UPD_DL_DONE);
    CHECK(np_updater_dl_progress() == 100);

    /* Network dies half-way: download must fail, never report success. */
    np_updater_start_check();
    wait_check();
    CHECK(np_updater_check_state() == NP_UPD_OK);
    g_download_fail = true;
    np_updater_start_download();
    wait_download();
    CHECK(np_updater_dl_state() == NP_UPD_DL_FAILED);
    CHECK(np_updater_dl_error()[0] != 0);
    g_download_fail = false;

    /* Digest mismatch: refuse and remove the tampered installer. */
    np_updater_start_check();
    wait_check();
    CHECK(np_updater_check_state() == NP_UPD_OK);
    g_download_data = "tampered-bytes";
    np_updater_start_download();
    wait_download();
    CHECK(np_updater_dl_state() == NP_UPD_DL_FAILED);
    CHECK(strstr(np_updater_dl_error(), "校验") != NULL);
    g_download_data = "installer-bytes";
}

int main(void) {
    t_preview();
    t_synctex();
    t_templates();
    t_tinytex();
    t_updater();
    printf("test_batch10: %d checks, %d failures\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
