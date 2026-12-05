/* Batch 10: minimum fail-closed coverage for modules that had no tests. */
#include "np_tinytex.h"
#include "np_synctex.h"
#include "np_updater.h"
#include "np_templates_online.h"
#include "np_preview.h"

#include <stdio.h>
#include <string.h>

static int g_pass = 0, g_fail = 0;
#define CHECK(c) do { if (c) { ++g_pass; } else { \
    fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

static void t_tinytex(void) {
    /* A too-small output buffer must fail instead of truncating a path. */
    char buf[4];   /* too small even for a bare "xelatex" command name */
    CHECK(!np_tinytex_engine(buf, sizeof buf));
    np_tinytex_reset();
    CHECK(np_tinytex_state() == 0);
    char path[128];
    np_tinytex_path_value(path, sizeof path);
    CHECK(path[sizeof path - 1] == 0);
}

static void t_synctex(void) {
    CHECK(np_synctex_load("__no_such_file__.synctex") == NULL);
    char file[128] = "untouched";
    int line = -1, col = -1;
    CHECK(np_synctex_locate(NULL, 1, 0.f, 0.f, file, sizeof file, &line, &col) == 0);
    CHECK(strcmp(file, "untouched") == 0);
}

static void t_updater(void) {
    /* Nothing has been checked or downloaded: never launch an installer. */
    CHECK(np_updater_check_state() == NP_UPD_IDLE);
    CHECK(np_updater_dl_state() == NP_UPD_DL_IDLE);
    CHECK(strcmp(np_updater_latest_tag(), "") == 0);
    CHECK(strcmp(np_updater_asset_url(), "") == 0);
    CHECK(!np_updater_install());
}

static void t_templates(void) {
    np_online_template t[NP_ONT_MAX];
    memset(t, 0, sizeof t);
    /* Empty query never reaches the network and returns zero hits. */
    CHECK(np_online_search(NULL, t, NP_ONT_MAX, NULL, NULL, NULL, 0) == 0);
    CHECK(np_online_search("", t, NP_ONT_MAX, NULL, NULL, NULL, 0) == 0);
    int n = np_online_curated(t, 1);
    CHECK(n >= 0 && n <= 1);
    CHECK(np_online_curated(NULL, 0) == 0);

    np_online_template x;
    memset(&x, 0, sizeof x);
    strcpy(x.full_name, "owner/repo");
    strcpy(x.branch, "main");
    char url[300];
    np_online_zip_url(&x, url, sizeof url);
    CHECK(strstr(url, "https://codeload.github.com/owner/repo/zip/refs/heads/main") != NULL);
    np_online_zip_url(&x, url, 8);
    CHECK(url[7] == 0);   /* bounded write */
}

static void t_preview(void) {
    CHECK(np_preview_detect(NULL) == NP_PREVIEW_OFF);
    CHECK(np_preview_detect("") == NP_PREVIEW_OFF);
    CHECK(np_preview_detect("notes.txt") == NP_PREVIEW_OFF);
    CHECK(np_preview_detect("main.tex") == NP_PREVIEW_LATEX);
    CHECK(strcmp(np_preview_kind_name(NP_PREVIEW_OFF), "") != 0);

    np_tex_job job;
    np_tex_job_init(&job);
    CHECK(np_tex_compile(NULL, "main.tex") == 0);
    CHECK(np_tex_compile(&job, NULL) == 0);
    np_tex_job_free(&job);
}

int main(void) {
    t_tinytex();
    t_synctex();
    t_updater();
    t_templates();
    t_preview();
    printf("test_b10_late_modules: %d checks, %d failures\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
