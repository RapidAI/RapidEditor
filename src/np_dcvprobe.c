/* np_dcvprobe.c - local backend discovery for np_docconv.
 *
 * Only discovers.  Never spawns, never installs, never writes.  Candidate
 * directories are built-in per canonical tool name; everything else flows
 * through the injected probes.  See np_dcvprobe.h for the full boundary. */
#include "np_dcvprobe.h"

#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* character gate                                                      */
/* ------------------------------------------------------------------ */

static bool plain_byte(unsigned char c)
{
    if (c < 0x20 || c == 0x7f) return false;             /* control       */
    if (c == '"' || c == '\'' || c == '`') return false; /* quotes        */
    if (c == '$' || c == '|' || c == '&' || c == ';') return false;
    if (c == '<' || c == '>') return false;              /* redirection   */
    if (c == '*' || c == '?') return false;              /* glob          */
    return true;
}

bool np_dcvp_path_clean(const char *s)
{
    size_t n;
    if (!s) return false;
    n = strlen(s);
    if (n == 0 || n >= NP_DCV_PATH_CAP) return false;
    if (s[0] == ' ' || s[0] == '\t' ||
        s[n - 1] == ' ' || s[n - 1] == '\t') return false;
    for (size_t i = 0; i < n; i++)
        if (!plain_byte((unsigned char)s[i])) return false;
    return true;
}

/* ------------------------------------------------------------------ */
/* built-in candidate sets (keyed by canonical tool name)              */
/* ------------------------------------------------------------------ */

typedef struct {
    const char *key;                        /* backend-name match key     */
    const char *tool;                       /* PATH search name           */
    const char *dirs[6];                    /* common install locations   */
} cand_set_t;

static const cand_set_t g_cands[] = {
    { "pandoc", "pandoc",
      { "C:\\Program Files\\Pandoc\\pandoc.exe",
        "C:\\Program Files (x86)\\Pandoc\\pandoc.exe",
        "/usr/bin/pandoc", "/usr/local/bin/pandoc",
        "/opt/homebrew/bin/pandoc", NULL } },
    { "libreoffice", "soffice",
      { "C:\\Program Files\\LibreOffice\\program\\soffice.exe",
        "C:\\Program Files (x86)\\LibreOffice\\program\\soffice.exe",
        "/usr/bin/soffice", "/opt/libreoffice/program/soffice",
        "/Applications/LibreOffice.app/Contents/MacOS/soffice", NULL } },
    { "latex", "pdflatex",
      { "C:\\Program Files\\MiKTeX\\miktex\\bin\\x64\\pdflatex.exe",
        "C:\\Program Files (x86)\\MiKTeX\\miktex\\bin\\pdflatex.exe",
        "C:\\texlive\\2025\\bin\\windows\\pdflatex.exe",
        "C:\\texlive\\2024\\bin\\windows\\pdflatex.exe",
        "/usr/bin/pdflatex", "/Library/TeX/texbin/pdflatex" } },
    { NULL, NULL, { NULL } }
};

/* Registry backend name -> canonical tool.  Match is case-insensitive and
 * substring-based so "pandoc", "LibreOffice-headless" and user-added
 * descriptors all resolve; anything else falls back to the name itself. */
static const cand_set_t *cand_for(const char *name)
{
    char lower[NP_DCV_NAME_CAP];
    size_t n;
    if (!name || !(n = strlen(name)) || n >= sizeof lower) return NULL;
    for (size_t i = 0; i < n; i++) {
        char c = name[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        lower[i] = c;
    }
    lower[n] = '\0';
    for (int i = 0; g_cands[i].key; i++) {
        const char *t = g_cands[i].key;
        size_t tl = strlen(t);
        for (size_t j = 0; j + tl <= n; j++)
            if (memcmp(lower + j, t, tl) == 0) return &g_cands[i];
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* probe                                                               */
/* ------------------------------------------------------------------ */

static void note_hit(char *note, size_t cap, np_dcvp_origin_t o)
{
    snprintf(note, cap, "%s",
             o == NP_DCVP_HIT_PATH ? "PATH 搜索命中，可一键设为默认后端"
                                   : "常见安装目录命中，可一键设为默认后端");
}

static void note_miss(char *note, size_t cap, const char *tool)
{
    snprintf(note, cap, "未发现 %s；请手动配置 exe，"
             "或使用内置 XML/ZIP 解析（F2/F5）", tool);
}

static void probe_one(const char *name, np_dcvp_exists_fn fe,
                      np_dcvp_search_fn ps, void *user, np_dcvp_hit_t *h)
{
    const cand_set_t *cs = cand_for(name);
    const char *tool = cs ? cs->tool : name;

    memset(h, 0, sizeof *h);
    snprintf(h->backend, sizeof h->backend, "%s", name);

    /* 1) injected PATH search */
    if (ps && tool && tool[0]) {
        char found[NP_DCV_PATH_CAP];
        if (ps(tool, found, sizeof found, user) &&
            np_dcvp_path_clean(found)) {
            h->found = true;
            h->origin = NP_DCVP_HIT_PATH;
            snprintf(h->exe, sizeof h->exe, "%s", found);
            note_hit(h->note, sizeof h->note, h->origin);
            return;
        }
    }

    /* 2) built-in common install dirs (read-only existence checks) */
    if (fe && cs) {
        for (int k = 0; k < 6 && cs->dirs[k]; k++) {
            if (fe(cs->dirs[k], user)) {
                h->found = true;
                h->origin = NP_DCVP_HIT_KNOWN_DIR;
                snprintf(h->exe, sizeof h->exe, "%s", cs->dirs[k]);
                note_hit(h->note, sizeof h->note, h->origin);
                return;
            }
        }
    }

    /* 3) explicit degraded note - never silent */
    note_miss(h->note, sizeof h->note, tool);
}

bool np_dcvp_probe(const np_dcv_registry_t *r,
                   np_dcvp_exists_fn fe, np_dcvp_search_fn ps, void *user,
                   np_dcvp_result_t *out)
{
    if (!r || !out) return false;
    memset(out, 0, sizeof *out);
    if (r->n < 0 || r->n > NP_DCV_BACKENDS_MAX) return false;

    for (int i = 0; i < r->n; i++) {
        const np_dcv_backend_t *b = &r->items[i];
        np_dcvp_hit_t *h = &out->items[out->n];

        /* Already manually configured: report that instead of guessing. */
        if (b->exe[0]) {
            memset(h, 0, sizeof *h);
            snprintf(h->backend, sizeof h->backend, "%s", b->name);
            h->found = true;
            h->origin = NP_DCVP_HIT_NONE;
            snprintf(h->exe, sizeof h->exe, "%s", b->exe);
            snprintf(h->note, sizeof h->note,
                     "已手动配置，探测仅确认不改动");
            out->n++;
            continue;
        }
        probe_one(b->name, fe, ps, user, h);
        out->n++;
    }
    return true;
}

/* Probe one auxiliary tool by name (e.g. "pdflatex") without needing a
 * registry entry.  Same gates as the registry loop; output is a plain hit
 * the caller may display but np_dcvp_apply still refuses (no backend to
 * configure - auxiliary tools are consumed by other backends). */
bool np_dcvp_probe_tool(const char *name,
                        np_dcvp_exists_fn fe, np_dcvp_search_fn ps,
                        void *user, np_dcvp_hit_t *out)
{
    if (!name || !name[0] || strlen(name) >= NP_DCV_NAME_CAP || !out)
        return false;
    probe_one(name, fe, ps, user, out);
    return true;
}

/* ------------------------------------------------------------------ */
/* opt-in apply                                                        */
/* ------------------------------------------------------------------ */

bool np_dcvp_apply(np_dcv_registry_t *r, const np_dcvp_result_t *res,
                   const char *backend_name)
{
    int idx;
    if (!r || !res || !backend_name) return false;
    idx = np_dcv_find(r, backend_name);
    if (idx < 0) return false;
    for (int i = 0; i < res->n; i++) {
        const np_dcvp_hit_t *h = &res->items[i];
        if (strcmp(h->backend, backend_name) != 0) continue;
        /* origin NONE means "already manually configured" - nothing to
         * apply, and silently enabling a disabled manual entry would be a
         * surprising side effect.  Refuse. */
        if (!h->found || h->origin == NP_DCVP_HIT_NONE || !h->exe[0])
            return false;
        /* Never clobber a different, manually configured exe. */
        if (r->items[idx].exe[0] &&
            strcmp(r->items[idx].exe, h->exe) != 0) return false;
        if (!np_dcv_set_exe(r, backend_name, h->exe, NULL)) return false;
        return np_dcv_enable(r, backend_name, true);
    }
    return false;   /* backend not present in this probe result */
}
