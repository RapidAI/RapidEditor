/* test_docconv.c - unit tests for the local document conversion bridge. */
#include "np_docconv.h"
#include <stdio.h>
#include <string.h>

static int checks = 0, failed = 0;
#define CHECK(x) do { checks++; if (!(x)) { \
    failed++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); } } while (0)

/* ---- injected process adapter (no real spawn) ---- */
typedef struct {
    int calls;
    bool ok;
    int exit_code;
    const char *reply;
    char seen_argv[NP_DCV_ARGV_MAX][NP_DCV_ARG_CAP];
    int seen_argc;
} mock_proc_t;

static bool mock_run(const char *const *argv, int argc, char *out, size_t cap,
                     int *exit_code, void *user)
{
    mock_proc_t *m = (mock_proc_t *)user;
    int i;
    m->calls++;
    m->seen_argc = argc;
    for (i = 0; i < argc && i < NP_DCV_ARGV_MAX; i++)
        snprintf(m->seen_argv[i], NP_DCV_ARG_CAP, "%s", argv[i]);
    if (m->reply) snprintf(out, cap, "%s", m->reply);
    if (exit_code) *exit_code = m->exit_code;
    return m->ok;
}

/* ------------------------------------------------------------------ */
static void t_queries(void)
{
    CHECK(strcmp(np_dcv_status_name(NP_DCV_OK), "OK") == 0);
    CHECK(strcmp(np_dcv_status_name(NP_DCV_DEGRADED), "DEGRADED") == 0);
    CHECK(strcmp(np_dcv_status_name(NP_DCV_NO_BACKEND), "NO_BACKEND") == 0);
    CHECK(strcmp(np_dcv_status_name(NP_DCV_UNSUPPORTED), "UNSUPPORTED") == 0);
    CHECK(strcmp(np_dcv_status_name(NP_DCV_BAD_PATH), "BAD_PATH") == 0);
    CHECK(strcmp(np_dcv_status_name(NP_DCV_BAD_FORMAT), "BAD_FORMAT") == 0);
    CHECK(strcmp(np_dcv_status_name(NP_DCV_BACKEND_FAIL), "BACKEND_FAIL") == 0);
    CHECK(strcmp(np_dcv_status_name(NP_DCV_TRUNCATED), "TRUNCATED") == 0);
    CHECK(strcmp(np_dcv_status_name((np_dcv_status_t)99), "UNKNOWN") == 0);

    CHECK(strcmp(np_dcv_fmt_name(NP_DCV_FMT_MD), "md") == 0);
    CHECK(strcmp(np_dcv_fmt_name(NP_DCV_FMT_PDF), "pdf") == 0);
    CHECK(strcmp(np_dcv_fmt_name(NP_DCV_FMT_XLSX), "xlsx") == 0);
    CHECK(np_dcv_fmt_name(NP_DCV_FMT_COUNT)[0] == '\0');
    CHECK(np_dcv_fmt_name((np_dcv_fmt_t)-1)[0] == '\0');

    CHECK(np_dcv_fmt_bit(NP_DCV_FMT_MD) == 1u);
    CHECK(np_dcv_fmt_bit(NP_DCV_FMT_PDF) == (1u << 4));
    CHECK(np_dcv_fmt_bit(NP_DCV_FMT_COUNT) == 0);
    CHECK(np_dcv_fmt_bit((np_dcv_fmt_t)-1) == 0);

    /* extension -> format mapping: case-insensitive, dot required */
    CHECK(np_dcv_fmt_from_ext("doc.md") == NP_DCV_FMT_MD);
    CHECK(np_dcv_fmt_from_ext("doc.MARKDOWN") == NP_DCV_FMT_MD);
    CHECK(np_dcv_fmt_from_ext("a.HTM") == NP_DCV_FMT_HTML);
    CHECK(np_dcv_fmt_from_ext("a.html") == NP_DCV_FMT_HTML);
    CHECK(np_dcv_fmt_from_ext("a.DOCX") == NP_DCV_FMT_DOCX);
    CHECK(np_dcv_fmt_from_ext("a.odt") == NP_DCV_FMT_ODT);
    CHECK(np_dcv_fmt_from_ext("a.pdf") == NP_DCV_FMT_PDF);
    CHECK(np_dcv_fmt_from_ext("a.txt") == NP_DCV_FMT_TXT);
    CHECK(np_dcv_fmt_from_ext("a.epub") == NP_DCV_FMT_EPUB);
    CHECK(np_dcv_fmt_from_ext("a.csv") == NP_DCV_FMT_CSV);
    CHECK(np_dcv_fmt_from_ext("a.xlsx") == NP_DCV_FMT_XLSX);
    CHECK(np_dcv_fmt_from_ext("a.pptx") == NP_DCV_FMT_PPTX);
    CHECK(np_dcv_fmt_from_ext(NULL) == NP_DCV_FMT_COUNT);
    CHECK(np_dcv_fmt_from_ext("") == NP_DCV_FMT_COUNT);
    CHECK(np_dcv_fmt_from_ext("noext") == NP_DCV_FMT_COUNT);
    CHECK(np_dcv_fmt_from_ext("dir.name/file") == NP_DCV_FMT_COUNT);
    CHECK(np_dcv_fmt_from_ext("a.unknown") == NP_DCV_FMT_COUNT);
}

static void t_registry(void)
{
    np_dcv_registry_t r;
    np_dcv_registry_init(&r);
    CHECK(r.n == 2);
    CHECK(strcmp(r.items[0].name, "pandoc") == 0);
    CHECK(strcmp(r.items[1].name, "LibreOffice-headless") == 0);
    CHECK(!r.items[0].enabled && r.items[0].exe[0] == '\0');
    CHECK(!r.items[1].enabled && r.items[1].exe[0] == '\0');
    CHECK(np_dcv_find(&r, "pandoc") == 0);
    CHECK(np_dcv_find(&r, "PANDOC") == 0);           /* case-insensitive */
    CHECK(np_dcv_find(&r, "LibreOffice-headless") == 1);
    CHECK(np_dcv_find(&r, "missing") == -1);
    CHECK(np_dcv_find(&r, "") == -1);
    CHECK(np_dcv_find(NULL, "pandoc") == -1);

    /* no exe -> cannot enable (fail-closed) */
    CHECK(!np_dcv_enable(&r, "pandoc", true));
    CHECK(!np_dcv_enable(&r, "missing", true));

    /* valid set_exe + version, then enable */
    CHECK(np_dcv_set_exe(&r, "pandoc", "C:/tools/pandoc.exe", "3.1.2"));
    CHECK(strcmp(r.items[0].exe, "C:/tools/pandoc.exe") == 0);
    CHECK(strcmp(r.items[0].version, "3.1.2") == 0);
    CHECK(np_dcv_enable(&r, "pandoc", true));
    CHECK(r.items[0].enabled);
    CHECK(np_dcv_enable(&r, "pandoc", false));
    CHECK(!r.items[0].enabled);

    /* illegal exe path: shell metacharacters / control chars rejected */
    CHECK(!np_dcv_set_exe(&r, "pandoc", "pandoc | calc", "1"));
    CHECK(!np_dcv_set_exe(&r, "pandoc", "pandoc;calc", "1"));
    CHECK(!np_dcv_set_exe(&r, "pandoc", "pandoc\ncalc", "1"));
    CHECK(!np_dcv_set_exe(&r, "pandoc", "", "1"));
    CHECK(!np_dcv_set_exe(&r, "pandoc", NULL, "1"));
    CHECK(!np_dcv_set_exe(&r, "missing", "x", "1"));
    CHECK(!np_dcv_set_exe(&r, "pandoc", "x", "bad\nversion"));
    /* failed set must not corrupt existing values */
    CHECK(strcmp(r.items[0].exe, "C:/tools/pandoc.exe") == 0);

    /* version may be empty / NULL */
    CHECK(np_dcv_set_exe(&r, "pandoc", "pandoc", NULL));
    CHECK(r.items[0].version[0] == '\0');
}

static void t_plan_degraded(void)
{
    np_dcv_registry_t r;
    np_dcv_job_t job;
    char note[200];
    np_dcv_status_t st;

    np_dcv_registry_init(&r);    /* both disabled -> degraded */
    memset(&job, 0x5A, sizeof job);
    memset(note, 0x5A, sizeof note);
    st = np_dcv_plan(&r, "doc.md", NP_DCV_FMT_PDF, "doc.pdf", NULL, &job, note, sizeof note);
    CHECK(st == NP_DCV_DEGRADED);
    CHECK(strstr(note, "XML/ZIP") != NULL);
    CHECK(job.src[0] == 0x5A);          /* fail-closed: outputs untouched */

    /* named-but-disabled backend also degrades */
    st = np_dcv_plan(&r, "doc.md", NP_DCV_FMT_PDF, "doc.pdf", "pandoc", &job, note, sizeof note);
    CHECK(st == NP_DCV_DEGRADED);
    CHECK(strstr(note, "XML/ZIP") != NULL);

    /* named but missing -> NO_BACKEND */
    CHECK(np_dcv_plan(&r, "doc.md", NP_DCV_FMT_PDF, "doc.pdf", "nope",
                     &job, note, sizeof note) == NP_DCV_NO_BACKEND);
}

static void t_plan_gates(void)
{
    np_dcv_registry_t r;
    np_dcv_job_t job;
    char note[200];

    np_dcv_registry_init(&r);
    CHECK(np_dcv_set_exe(&r, "pandoc", "pandoc", "3.1"));
    CHECK(np_dcv_enable(&r, "pandoc", true));

    /* NULL args */
    CHECK(np_dcv_plan(NULL, "a.md", NP_DCV_FMT_PDF, "a.pdf", NULL, &job, note, sizeof note) == NP_DCV_BAD_PATH);
    CHECK(np_dcv_plan(&r, NULL, NP_DCV_FMT_PDF, "a.pdf", NULL, &job, note, sizeof note) == NP_DCV_BAD_PATH);
    CHECK(np_dcv_plan(&r, "a.md", NP_DCV_FMT_PDF, NULL, NULL, &job, note, sizeof note) == NP_DCV_BAD_PATH);
    CHECK(np_dcv_plan(&r, "a.md", NP_DCV_FMT_PDF, "a.pdf", NULL, NULL, note, sizeof note) == NP_DCV_BAD_PATH);

    /* illegal paths */
    CHECK(np_dcv_plan(&r, "", NP_DCV_FMT_PDF, "a.pdf", NULL, &job, note, sizeof note) == NP_DCV_BAD_PATH);
    CHECK(np_dcv_plan(&r, "a.md", NP_DCV_FMT_PDF, "", NULL, &job, note, sizeof note) == NP_DCV_BAD_PATH);
    CHECK(np_dcv_plan(&r, "a|b.md", NP_DCV_FMT_PDF, "a.pdf", NULL, &job, note, sizeof note) == NP_DCV_BAD_PATH);
    CHECK(np_dcv_plan(&r, "a.md;calc", NP_DCV_FMT_PDF, "a.pdf", NULL, &job, note, sizeof note) == NP_DCV_BAD_PATH);
    CHECK(np_dcv_plan(&r, "a.md", NP_DCV_FMT_PDF, "a>pdf", NULL, &job, note, sizeof note) == NP_DCV_BAD_PATH);

    /* src == dst (case-insensitive) */
    CHECK(np_dcv_plan(&r, "a.md", NP_DCV_FMT_MD, "A.MD", NULL, &job, note, sizeof note) == NP_DCV_BAD_PATH);

    /* unknown source extension / invalid target format */
    CHECK(np_dcv_plan(&r, "a.bin", NP_DCV_FMT_PDF, "a.pdf", NULL, &job, note, sizeof note) == NP_DCV_BAD_FORMAT);
    CHECK(np_dcv_plan(&r, "a.md", NP_DCV_FMT_COUNT, "a.pdf", NULL, &job, note, sizeof note) == NP_DCV_BAD_FORMAT);
    CHECK(np_dcv_plan(&r, "a.md", (np_dcv_fmt_t)-1, "a.pdf", NULL, &job, note, sizeof note) == NP_DCV_BAD_FORMAT);

    /* pandoc cannot read xlsx -> unsupported */
    CHECK(np_dcv_plan(&r, "a.xlsx", NP_DCV_FMT_PDF, "a.pdf", "pandoc", &job, note, sizeof note) == NP_DCV_UNSUPPORTED);
    CHECK(np_dcv_plan(&r, "a.xlsx", NP_DCV_FMT_PDF, "a.pdf", NULL, &job, note, sizeof note) == NP_DCV_DEGRADED);
}

static void t_plan_argv(void)
{
    np_dcv_registry_t r;
    np_dcv_job_t job;
    char note[200], render[2048];
    np_dcv_status_t st;

    np_dcv_registry_init(&r);
    CHECK(np_dcv_set_exe(&r, "pandoc", "C:/Program Files/pandoc.exe", "3.1.2"));
    CHECK(np_dcv_enable(&r, "pandoc", true));

    memset(&job, 0, sizeof job);
    st = np_dcv_plan(&r, "notes.md", NP_DCV_FMT_DOCX, "out/notes.docx",
                    NULL, &job, note, sizeof note);
    CHECK(st == NP_DCV_OK);
    CHECK(job.backend == 0);
    CHECK(job.from == NP_DCV_FMT_MD && job.to == NP_DCV_FMT_DOCX);
    CHECK(strcmp(job.src, "notes.md") == 0);
    CHECK(strcmp(job.dst, "out/notes.docx") == 0);
    CHECK(job.argc == 5);
    CHECK(strcmp(job.argv[0], "C:/Program Files/pandoc.exe") == 0); /* spaces preserved */
    CHECK(strcmp(job.argv[1], "--from=markdown") == 0);   /* pandoc alias, not "md" */
    CHECK(strcmp(job.argv[2], "--to=docx") == 0);
    CHECK(strcmp(job.argv[3], "notes.md") == 0);
    CHECK(strcmp(job.argv[4], "--output=out/notes.docx") == 0);
    CHECK(strstr(job.provenance, "pandoc") != NULL);
    CHECK(strstr(job.provenance, "3.1.2") != NULL);
    CHECK(strstr(job.provenance, "pandoc.exe") != NULL);
    CHECK(np_dcv_job_render(&job, render, sizeof render));
    CHECK(strstr(render, "notes.md") != NULL && strstr(render, "docx") != NULL);

    /* pandoc 3.x format vocabulary: txt output expands to "plain" (built-in
     * alias), txt input is unsupported (no "txt" reader in pandoc). */
    st = np_dcv_plan(&r, "notes.md", NP_DCV_FMT_TXT, "out/notes.txt",
                    "pandoc", &job, note, sizeof note);
    CHECK(st == NP_DCV_OK);
    CHECK(strcmp(job.argv[2], "--to=plain") == 0);
    st = np_dcv_plan(&r, "notes.txt", NP_DCV_FMT_DOCX, "out/notes.docx",
                    "pandoc", &job, note, sizeof note);
    CHECK(st == NP_DCV_UNSUPPORTED);
    /* canonical short names unchanged: UI label and job render keep "md" */
    CHECK(strcmp(np_dcv_fmt_name(NP_DCV_FMT_MD), "md") == 0);

    /* render fails on tiny buffer, leaves output untouched */
    render[0] = 'Z'; render[1] = '\0';
    CHECK(!np_dcv_job_render(&job, render, 4));
    CHECK(render[0] == 'Z');
}

static void t_plan_libreoffice(void)
{
    np_dcv_registry_t r;
    np_dcv_job_t job;
    char note[200];
    np_dcv_status_t st;

    np_dcv_registry_init(&r);
    CHECK(np_dcv_set_exe(&r, "LibreOffice-headless", "soffice", "24.2"));
    CHECK(np_dcv_enable(&r, "LibreOffice-headless", true));

    st = np_dcv_plan(&r, "report.docx", NP_DCV_FMT_PDF, "D:/out/report.pdf",
                    NULL, &job, note, sizeof note);
    CHECK(st == NP_DCV_OK);
    CHECK(job.backend == 1);
    CHECK(job.argc == 7);
    CHECK(strcmp(job.argv[0], "soffice") == 0);
    CHECK(strcmp(job.argv[1], "--headless") == 0);
    CHECK(strcmp(job.argv[2], "--convert-to") == 0);
    CHECK(strcmp(job.argv[3], "pdf") == 0);
    CHECK(strcmp(job.argv[4], "--outdir") == 0);
    CHECK(strcmp(job.argv[5], "D:/out") == 0);   /* parent dir expansion */
    CHECK(strcmp(job.argv[6], "report.docx") == 0);

    /* auto-pick: pandoc registered but disabled -> LO still chosen */
    CHECK(np_dcv_set_exe(&r, "pandoc", "pandoc", "3"));
    CHECK(!r.items[0].enabled);
    CHECK(np_dcv_plan(&r, "sheet.xlsx", NP_DCV_FMT_PDF, "sheet.pdf", NULL,
                     &job, note, sizeof note) == NP_DCV_OK);
    CHECK(job.backend == 1);
}

static void t_plan_boundary(void)
{
    np_dcv_registry_t r;
    np_dcv_job_t job;
    char note[200], long_path[NP_DCV_PATH_CAP + 8];
    size_t i;
    np_dcv_status_t st;

    np_dcv_registry_init(&r);
    CHECK(np_dcv_set_exe(&r, "pandoc", "pandoc", "3"));
    CHECK(np_dcv_enable(&r, "pandoc", true));

    /* note may be NULL / cap 0 on success */
    CHECK(np_dcv_plan(&r, "a.md", NP_DCV_FMT_PDF, "a.pdf", "pandoc",
                     &job, NULL, 0) == NP_DCV_OK);

    /* overlong path -> truncated */
    for (i = 0; i < sizeof long_path - 1; i++) long_path[i] = 'a';
    long_path[sizeof long_path - 1] = '\0';
    long_path[sizeof long_path - 2] = 'd';
    long_path[sizeof long_path - 3] = 'm';
    long_path[sizeof long_path - 4] = '.';
    st = np_dcv_plan(&r, long_path, NP_DCV_FMT_PDF, "a.pdf", NULL, &job, note, sizeof note);
    CHECK(st == NP_DCV_TRUNCATED || st == NP_DCV_BAD_PATH);  /* path_ok gate */
}

static void t_run(void)
{
    np_dcv_registry_t r;
    np_dcv_job_t job;
    np_dcv_result_t res;
    mock_proc_t m;
    char rendered[4096];

    np_dcv_registry_init(&r);
    CHECK(np_dcv_set_exe(&r, "pandoc", "pandoc", "3"));
    CHECK(np_dcv_enable(&r, "pandoc", true));
    CHECK(np_dcv_plan(&r, "a.md", NP_DCV_FMT_PDF, "a.pdf", NULL,
                     &job, NULL, 0) == NP_DCV_OK);

    /* NULL callback -> NO_BACKEND, no output touched */
    memset(&res, 0x5A, sizeof res);
    CHECK(np_dcv_run(&job, NULL, NULL, &res) == NP_DCV_NO_BACKEND);
    CHECK(res.status == 0x5A5A5A5A);    /* untouched */

    /* success */
    memset(&m, 0, sizeof m);
    m.ok = true; m.exit_code = 0; m.reply = "converted ok\n";
    CHECK(np_dcv_run(&job, mock_run, &m, &res) == NP_DCV_OK);
    CHECK(m.calls == 1 && m.seen_argc == job.argc);
    CHECK(strcmp(m.seen_argv[0], "pandoc") == 0);
    CHECK(strcmp(res.out, "converted ok ") == 0);  /* \n replaced by space */
    CHECK(res.exit_code == 0);
    CHECK(strcmp(res.job.src, "a.md") == 0);
    CHECK(strstr(res.note, "候选") != NULL);
    CHECK(np_dcv_render(&res, rendered, sizeof rendered));
    CHECK(strstr(rendered, "OK") != NULL);

    /* control characters in backend output sanitized */
    m.reply = "a\tb\rc\x01" "d";   /* \x01 split: avoid \x01d -> 0x1D */
    CHECK(np_dcv_run(&job, mock_run, &m, &res) == NP_DCV_OK);
    CHECK(strcmp(res.out, "a bc d") == 0);  /* \t and 0x01 -> space, \r dropped */

    /* backend failure: non-zero exit / false return */
    m.ok = false; m.exit_code = 3; m.reply = "boom";
    CHECK(np_dcv_run(&job, mock_run, &m, &res) == NP_DCV_BACKEND_FAIL);
    CHECK(res.status == NP_DCV_BACKEND_FAIL);
    CHECK(res.exit_code == 3);
    CHECK(strcmp(res.out, "boom") == 0);
    CHECK(res.job.backend == -1);      /* no candidate job on failure */
    CHECK(strstr(res.note, "XML/ZIP") != NULL);

    m.ok = true; m.exit_code = 1;
    CHECK(np_dcv_run(&job, mock_run, &m, &res) == NP_DCV_BACKEND_FAIL);

    /* NULL args */
    CHECK(np_dcv_run(NULL, mock_run, &m, &res) == NP_DCV_BAD_PATH);
    CHECK(np_dcv_run(&job, mock_run, &m, NULL) == NP_DCV_BAD_PATH);

    /* render failure on tiny buffer */
    CHECK(!np_dcv_render(&res, rendered, 2));
}

static void t_persistence(void)
{
    np_dcv_registry_t r, back;
    char buf[NP_DCV_SAVE_CAP], bad[NP_DCV_SAVE_CAP];

    np_dcv_registry_init(&r);
    CHECK(np_dcv_set_exe(&r, "pandoc", "C:/tools/pandoc.exe", "3.1"));
    CHECK(np_dcv_enable(&r, "pandoc", true));
    CHECK(np_dcv_set_exe(&r, "LibreOffice-headless", "soffice", "24.2"));

    CHECK(np_dcv_registry_save(&r, buf, sizeof buf));
    CHECK(strstr(buf, "pandoc|") != NULL);
    CHECK(strstr(buf, "LibreOffice-headless|") != NULL);
    CHECK(strstr(buf, "|1|") != NULL);   /* enabled flag */

    np_dcv_registry_init(&back);
    CHECK(np_dcv_registry_load(&back, buf));
    CHECK(back.n == 2);
    CHECK(back.items[0].enabled);
    CHECK(strcmp(back.items[0].exe, "C:/tools/pandoc.exe") == 0);
    CHECK(strcmp(back.items[0].version, "3.1") == 0);
    CHECK(!back.items[1].enabled);
    CHECK(strcmp(back.items[1].exe, "soffice") == 0);
    /* argv templates and masks restored from built-ins, NOT from config */
    CHECK(strcmp(back.items[0].argv_tpl[0], "{exe}") == 0);
    CHECK(back.items[0].argc == 5);
    CHECK(back.items[0].in_mask == r.items[0].in_mask);

    /* save/load failure guards */
    CHECK(!np_dcv_registry_save(NULL, buf, sizeof buf));
    CHECK(!np_dcv_registry_save(&r, NULL, sizeof buf));
    CHECK(!np_dcv_registry_save(&r, buf, 4));
    CHECK(!np_dcv_registry_load(NULL, buf));
    CHECK(!np_dcv_registry_load(&back, NULL));
    CHECK(!np_dcv_registry_load(&back, ""));

    /* malformed inputs: whole-line rejection, registry untouched */
    memset(&back, 0x5A, sizeof back);
    {
        static const char *cases[] = {
            "pandoc",                                   /* too few fields */
            "pandoc|x|1|1",                             /* 4 fields */
            "pandoc|x|1|1|note|extra",                  /* 6 fields */
            "unknown|x|1|1|note",                       /* unknown backend */
            "pandoc|x|1|2|note",                        /* bad enable flag */
            "pandoc|x|1|yes|note",                      /* bad enable flag */
            "pandoc||1|1|note",                         /* empty exe + enabled */
            ";",                                        /* trailing separator */
            "pandoc|x|1|1|note;",                       /* trailing ; */
            "pandoc|x|1|1|note;;LibreOffice-headless|y|1|0|n",
            "pandoc|x|1|1|note;LibreOffice-headless|y|1|1"
        };
        size_t i;
        for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
            memcpy(bad, &back, sizeof bad < sizeof back ? sizeof bad : sizeof back);
            CHECK(!np_dcv_registry_load(&back, cases[i]));
            CHECK(back.items[0].name[0] == 0x5A);       /* untouched */
        }
    }

    /* empty version/exe allowed when disabled */
    CHECK(np_dcv_registry_load(&back, "pandoc|| |0|note"));
    CHECK(!back.items[0].enabled && back.items[0].exe[0] == '\0');
}

static void t_tamper(void)
{
    np_dcv_registry_t r;
    np_dcv_job_t job;
    char buf[NP_DCV_SAVE_CAP];
    char evil[512];
    np_dcv_registry_init(&r);
    CHECK(np_dcv_set_exe(&r, "pandoc", "pandoc", "3"));
    CHECK(np_dcv_enable(&r, "pandoc", true));
    CHECK(np_dcv_registry_save(&r, buf, sizeof buf));

    /* Shell metacharacters in the configured exe path are rejected.  The
     * argv template is built in and cannot be replaced by config text. */
    snprintf(evil, sizeof evil, "pandoc|calc.exe&whoami|3|1|evil");
    CHECK(!np_dcv_registry_load(&r, evil));
    CHECK(strcmp(r.items[0].exe, "pandoc") == 0);       /* untouched */
    CHECK(strcmp(r.items[0].argv_tpl[0], "{exe}") == 0);
    CHECK(np_dcv_plan(&r, "a.md", NP_DCV_FMT_PDF, "a.pdf", NULL,
                     &job, NULL, 0) == NP_DCV_OK);
    CHECK(strcmp(job.argv[0], "pandoc") == 0);          /* not calc.exe */
}

int main(void)
{
    t_queries();
    t_registry();
    t_plan_degraded();
    t_plan_gates();
    t_plan_argv();
    t_plan_libreoffice();
    t_plan_boundary();
    t_run();
    t_persistence();
    t_tamper();
    printf("test_docconv: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
