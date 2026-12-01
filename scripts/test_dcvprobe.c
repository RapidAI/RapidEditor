/* test_dcvprobe.c - unit tests for the docconv backend discovery layer. */
#include "np_dcvprobe.h"
#include <stdio.h>
#include <string.h>

static int checks = 0, failed = 0;
#define CHECK(x) do { checks++; if (!(x)) { \
    failed++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); } } while (0)

/* ---- injected probes ---- */
typedef struct {
    int  fe_calls;
    int  ps_calls;
    bool ps_ok;                 /* PATH search reports a hit            */
    const char *ps_reply;       /* full path returned by PATH search    */
    char ps_name[64];           /* last name the PATH search received   */
    char ps_first[64];          /* first name the PATH search received  */
    const char *fe_hit;         /* single path the existence probe knows*/
} mock_probe_t;

static bool mock_fe(const char *path, void *user)
{
    mock_probe_t *m = (mock_probe_t *)user;
    m->fe_calls++;
    return m->fe_hit && strcmp(path, m->fe_hit) == 0;
}

static bool mock_ps(const char *name, char *out, size_t cap, void *user)
{
    mock_probe_t *m = (mock_probe_t *)user;
    m->ps_calls++;
    snprintf(m->ps_name, sizeof m->ps_name, "%s", name);
    if (m->ps_calls == 1)
        snprintf(m->ps_first, sizeof m->ps_first, "%s", name);
    if (!m->ps_ok || !m->ps_reply) return false;
    snprintf(out, cap, "%s", m->ps_reply);
    return true;
}

static void make_registry(np_dcv_registry_t *r)
{
    np_dcv_registry_init(r);
    CHECK(np_dcv_find(r, "pandoc") >= 0);
    CHECK(np_dcv_find(r, "LibreOffice-headless") >= 0);
}

/* ------------------------------------------------------------------ */
static void t_path_clean(void)
{
    CHECK(np_dcvp_path_clean("C:\\Program Files\\Pandoc\\pandoc.exe"));
    CHECK(np_dcvp_path_clean("/usr/bin/pandoc"));
    CHECK(np_dcvp_path_clean("x"));
    CHECK(np_dcvp_path_clean("a b c"));             /* inner spaces fine */

    CHECK(!np_dcvp_path_clean(NULL));
    CHECK(!np_dcvp_path_clean(""));
    CHECK(!np_dcvp_path_clean(" leading"));
    CHECK(!np_dcvp_path_clean("trailing "));
    CHECK(!np_dcvp_path_clean("C:\\x\"y\\pandoc.exe"));
    CHECK(!np_dcvp_path_clean("C:\\x'y\\pandoc.exe"));
    CHECK(!np_dcvp_path_clean("C:\\x`y\\pandoc.exe"));
    CHECK(!np_dcvp_path_clean("C:\\x$y\\pandoc.exe"));
    CHECK(!np_dcvp_path_clean("C:\\x|y\\pandoc.exe"));
    CHECK(!np_dcvp_path_clean("C:\\x&y\\pandoc.exe"));
    CHECK(!np_dcvp_path_clean("C:\\x;y\\pandoc.exe"));
    CHECK(!np_dcvp_path_clean("C:\\x<y\\pandoc.exe"));
    CHECK(!np_dcvp_path_clean("C:\\x>y\\pandoc.exe"));
    CHECK(!np_dcvp_path_clean("C:\\x*y\\pandoc.exe"));
    CHECK(!np_dcvp_path_clean("C:\\x?y\\pandoc.exe"));
    {
        char overlong[NP_DCV_PATH_CAP + 8];
        memset(overlong, 'a', sizeof overlong - 1);
        overlong[sizeof overlong - 1] = '\0';
        CHECK(!np_dcvp_path_clean(overlong));
    }
    CHECK(!np_dcvp_path_clean("C:\\x\x01y"));
    CHECK(!np_dcvp_path_clean("C:\\x\x7fy"));
}

static void t_probe_path_hit(void)
{
    np_dcv_registry_t r;
    np_dcvp_result_t res;
    mock_probe_t m;
    memset(&m, 0, sizeof m);
    m.ps_ok = true;
    m.ps_reply = "C:\\tools\\pandoc.exe";
    make_registry(&r);

    CHECK(np_dcvp_probe(&r, mock_fe, mock_ps, &m, &res));
    CHECK(res.n == 2);
    CHECK(strcmp(res.items[0].backend, "pandoc") == 0);
    CHECK(res.items[0].found);
    CHECK(res.items[0].origin == NP_DCVP_HIT_PATH);
    CHECK(strcmp(res.items[0].exe, "C:\\tools\\pandoc.exe") == 0);
    CHECK(strstr(res.items[0].note, "PATH") != NULL);
    /* canonical tool name was searched, not the registry display name */
    CHECK(strcmp(m.ps_first, "pandoc") == 0);
    CHECK(m.ps_calls == 2);                 /* one per backend             */
    CHECK(m.fe_calls == 0);                 /* PATH hit short-circuits dirs */

    /* LibreOffice falls back to dirs only when PATH misses its name */
    m.ps_reply = NULL; m.ps_ok = false;
    CHECK(np_dcvp_probe(&r, mock_fe, mock_ps, &m, &res));
    CHECK(strcmp(m.ps_name, "soffice") == 0);
    CHECK(!res.items[1].found);
    CHECK(strstr(res.items[1].note, "soffice") != NULL);
    CHECK(strstr(res.items[1].note, "F2/F5") != NULL);
}

static void t_probe_known_dir_hit(void)
{
    np_dcv_registry_t r;
    np_dcvp_result_t res;
    mock_probe_t m;
    memset(&m, 0, sizeof m);
    m.fe_hit = "C:\\Program Files\\LibreOffice\\program\\soffice.exe";
    make_registry(&r);

    CHECK(np_dcvp_probe(&r, mock_fe, mock_ps, &m, &res));
    CHECK(res.n == 2);
    CHECK(!res.items[0].found);                 /* pandoc miss            */
    CHECK(strstr(res.items[0].note, "F2/F5") != NULL);
    CHECK(res.items[1].found);
    CHECK(res.items[1].origin == NP_DCVP_HIT_KNOWN_DIR);
    CHECK(strcmp(res.items[1].exe, m.fe_hit) == 0);
    CHECK(strstr(res.items[1].note, "目录") != NULL);
    CHECK(strcmp(m.ps_name, "soffice") == 0);   /* PATH searched before dirs */
}

static void t_probe_all_miss(void)
{
    np_dcv_registry_t r;
    np_dcvp_result_t res;
    mock_probe_t m;
    memset(&m, 0, sizeof m);
    make_registry(&r);

    CHECK(np_dcvp_probe(&r, mock_fe, mock_ps, &m, &res));
    CHECK(res.n == 2);
    for (int i = 0; i < 2; i++) {
        CHECK(!res.items[i].found);
        CHECK(res.items[i].exe[0] == '\0');
        CHECK(res.items[i].origin == NP_DCVP_HIT_NONE);
        CHECK(strstr(res.items[i].note, "XML/ZIP") != NULL);
    }
    CHECK(m.ps_calls == 2);
    CHECK(m.fe_calls > 0);      /* known dirs still checked exhaustively  */
}

static void t_probe_null_callbacks(void)
{
    np_dcv_registry_t r;
    np_dcvp_result_t res;
    make_registry(&r);
    CHECK(np_dcvp_probe(&r, NULL, NULL, NULL, &res));
    CHECK(res.n == 2);
    CHECK(!res.items[0].found && !res.items[1].found);
    CHECK(strstr(res.items[0].note, "pandoc") != NULL);
    CHECK(strstr(res.items[1].note, "soffice") != NULL);

    /* only existence probe: dirs still reachable */
    mock_probe_t m;
    memset(&m, 0, sizeof m);
    m.fe_hit = "/usr/bin/pandoc";
    CHECK(np_dcvp_probe(&r, mock_fe, NULL, &m, &res));
    CHECK(res.items[0].found);
    CHECK(res.items[0].origin == NP_DCVP_HIT_KNOWN_DIR);
    CHECK(!res.items[1].found);
}

static void t_probe_rejects_dirty_path(void)
{
    np_dcv_registry_t r;
    np_dcvp_result_t res;
    mock_probe_t m;
    memset(&m, 0, sizeof m);
    m.ps_ok = true;
    make_registry(&r);

    /* PATH hits that contain shell-ish bytes must be dropped, not trusted */
    const char *bad[] = {
        "C:\\x|y\\pandoc.exe", "C:\\x;y\\pandoc.exe",
        "C:\\x\"y\\pandoc.exe", "  spaced  ", ""
    };
    for (int i = 0; i < 5; i++) {
        m.ps_reply = bad[i];
        CHECK(np_dcvp_probe(&r, mock_fe, mock_ps, &m, &res));
        CHECK(!res.items[0].found);
    }
}

static void t_probe_custom_backend(void)
{
    np_dcv_registry_t r;
    np_dcvp_result_t res;
    mock_probe_t m;
    memset(&m, 0, sizeof m);
    m.ps_ok = true;
    m.ps_reply = "/opt/bin/wkhtmltopdf";
    /* hand-built one-entry registry with a non-builtin name */
    np_dcv_registry_t custom;
    memset(&custom, 0, sizeof custom);
    custom.n = 1;
    snprintf(custom.items[0].name, sizeof custom.items[0].name, "wkhtmltool");
    custom.items[0].in_mask = custom.items[0].out_mask = 0;

    CHECK(np_dcvp_probe(&custom, mock_fe, mock_ps, &m, &res));
    CHECK(res.n == 1);
    CHECK(strcmp(m.ps_name, "wkhtmltool") == 0);   /* name used verbatim */
    CHECK(res.items[0].found);
    CHECK(res.items[0].origin == NP_DCVP_HIT_PATH);
    (void)r;
}

static void t_probe_configured_backend(void)
{
    np_dcv_registry_t r;
    np_dcvp_result_t res;
    mock_probe_t m;
    memset(&m, 0, sizeof m);
    m.ps_ok = true;
    m.ps_reply = "C:\\elsewhere\\pandoc.exe";
    make_registry(&r);
    CHECK(np_dcv_set_exe(&r, "pandoc", "C:\\my\\pandoc.exe", "3.1"));

    CHECK(np_dcvp_probe(&r, mock_fe, mock_ps, &m, &res));
    CHECK(res.items[0].found);
    CHECK(res.items[0].origin == NP_DCVP_HIT_NONE);
    CHECK(strcmp(res.items[0].exe, "C:\\my\\pandoc.exe") == 0);
    CHECK(strstr(res.items[0].note, "已手动配置") != NULL);
    CHECK(m.ps_calls == 1);     /* configured backend skips PATH search */
}

static void t_apply(void)
{
    np_dcv_registry_t r;
    np_dcvp_result_t res;
    mock_probe_t m;
    memset(&m, 0, sizeof m);
    m.ps_ok = true;
    m.ps_reply = "C:\\tools\\pandoc.exe";
    make_registry(&r);

    CHECK(!np_dcvp_apply(NULL, NULL, NULL));
    CHECK(!np_dcvp_apply(&r, &res, "pandoc"));      /* empty result        */
    CHECK(np_dcvp_probe(&r, mock_fe, mock_ps, &m, &res));

    CHECK(np_dcvp_apply(&r, &res, "pandoc"));
    CHECK(strcmp(r.items[np_dcv_find(&r, "pandoc")].exe,
                 "C:\\tools\\pandoc.exe") == 0);
    CHECK(r.items[np_dcv_find(&r, "pandoc")].enabled);
    CHECK(r.items[np_dcv_find(&r, "pandoc")].version[0] == '\0');  /* honest */

    /* unknown backend refused */
    CHECK(!np_dcvp_apply(&r, &res, "no-such-backend"));
    /* not-found hit refused */
    {
        np_dcvp_result_t miss;
        memset(&miss, 0, sizeof miss);
        miss.n = 1;
        snprintf(miss.items[0].backend, sizeof miss.items[0].backend, "pandoc");
        CHECK(!np_dcvp_apply(&r, &miss, "pandoc"));
    }
    /* clobber of a different manual exe refused */
    CHECK(np_dcv_set_exe(&r, "LibreOffice-headless", "C:\\my\\soffice.exe", NULL));
    m.ps_ok = true;
    m.ps_reply = "C:\\other\\soffice.exe";
    CHECK(np_dcvp_probe(&r, mock_fe, mock_ps, &m, &res));
    /* configured backend is reported as found/确认不改，PATH 不再探测 */
    CHECK(res.items[1].found);
    CHECK(res.items[1].origin == NP_DCVP_HIT_NONE);
    CHECK(!np_dcvp_apply(&r, &res, "LibreOffice-headless"));
    CHECK(strcmp(r.items[np_dcv_find(&r, "LibreOffice-headless")].exe,
                 "C:\\my\\soffice.exe") == 0);

    /* re-probing the applied backend reports configured; apply now refuses
     * (nothing new to apply) and the enabled state is preserved */
    m.ps_reply = "C:\\tools\\pandoc.exe";
    CHECK(np_dcvp_probe(&r, mock_fe, mock_ps, &m, &res));
    CHECK(res.items[0].origin == NP_DCVP_HIT_NONE);
    CHECK(!np_dcvp_apply(&r, &res, "pandoc"));
    CHECK(r.items[np_dcv_find(&r, "pandoc")].enabled);
    CHECK(strcmp(r.items[np_dcv_find(&r, "pandoc")].exe,
                 "C:\\tools\\pandoc.exe") == 0);
}

static void t_probe_tool_aux(void)
{
    np_dcvp_hit_t h;
    np_dcv_registry_t r;
    mock_probe_t m;
    memset(&m, 0, sizeof m);
    m.ps_ok = true;
    m.ps_reply = "/usr/bin/pdflatex";
    make_registry(&r);

    /* registry backends never match the latex key: only pandoc/soffice
     * are searched in the loop (2 calls, none for pdflatex) */
    {
        np_dcvp_result_t res;
        CHECK(np_dcvp_probe(&r, mock_fe, mock_ps, &m, &res));
        CHECK(m.ps_calls == 2);
        CHECK(strcmp(m.ps_first, "pandoc") == 0);
        CHECK(strcmp(m.ps_name, "soffice") == 0);
    }

    CHECK(np_dcvp_probe_tool("pdflatex", mock_fe, mock_ps, &m, &h));
    CHECK(h.found);
    CHECK(h.origin == NP_DCVP_HIT_PATH);
    CHECK(strcmp(h.exe, "/usr/bin/pdflatex") == 0);
    CHECK(strcmp(m.ps_name, "pdflatex") == 0);  /* canonical tool name   */

    /* all-miss still explicit */
    m.ps_ok = false; m.ps_reply = NULL;
    CHECK(np_dcvp_probe_tool("pdflatex", mock_fe, mock_ps, &m, &h));
    CHECK(!h.found);
    CHECK(strstr(h.note, "pdflatex") != NULL);
    CHECK(strstr(h.note, "XML/ZIP") != NULL);

    /* MiKTeX/TeX Live known dir reachable without PATH */
    memset(&m, 0, sizeof m);
    m.fe_hit = "C:\\texlive\\2025\\bin\\windows\\pdflatex.exe";
    CHECK(np_dcvp_probe_tool("latex", mock_fe, mock_ps, &m, &h));
    CHECK(h.found);
    CHECK(h.origin == NP_DCVP_HIT_KNOWN_DIR);

    /* invalid args */
    CHECK(!np_dcvp_probe_tool(NULL, mock_fe, mock_ps, &m, &h));
    CHECK(!np_dcvp_probe_tool("", mock_fe, mock_ps, &m, &h));
    CHECK(!np_dcvp_probe_tool("pdflatex", mock_fe, mock_ps, &m, NULL));

    /* auxiliary tool cannot be applied - no such backend in registry */
    {
        np_dcvp_result_t res;
        memset(&res, 0, sizeof res);
        res.n = 1;
        res.items[0] = h;
        CHECK(!np_dcvp_apply(&r, &res, "pdflatex"));
    }
}

static void t_probe_invalid_args(void)
{
    np_dcv_registry_t r;
    np_dcvp_result_t res;
    make_registry(&r);
    CHECK(!np_dcvp_probe(NULL, NULL, NULL, NULL, &res));
    CHECK(!np_dcvp_probe(&r, NULL, NULL, NULL, NULL));
    res.n = 12345;   /* must be reset by the failure path */
    CHECK(!np_dcvp_probe(NULL, NULL, NULL, NULL, &res));
}

int main(void)
{
    t_path_clean();
    t_probe_path_hit();
    t_probe_known_dir_hit();
    t_probe_all_miss();
    t_probe_null_callbacks();
    t_probe_rejects_dirty_path();
    t_probe_custom_backend();
    t_probe_configured_backend();
    t_probe_tool_aux();
    t_apply();
    t_probe_invalid_args();

    printf("test_dcvprobe: %d checks, %d failures\n", checks, failed);
    return failed ? 1 : 0;
}
