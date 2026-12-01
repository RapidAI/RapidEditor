#include "np_docconv.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Case-insensitive compare without strcasecmp (not in MSVC's C99 subset). */
static int dc_nicmp(const char *a, const char *b)
{
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a, cb = (unsigned char)*b;
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb - 'A' + 'a');
        if (ca != cb) return (int)ca - (int)cb;
        a++; b++;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

/* ------------------------------------------------------------------ */
/* queries                                                             */
/* ------------------------------------------------------------------ */

const char *np_dcv_status_name(np_dcv_status_t s)
{
    switch (s) {
    case NP_DCV_OK:          return "OK";
    case NP_DCV_DEGRADED:    return "DEGRADED";
    case NP_DCV_NO_BACKEND:  return "NO_BACKEND";
    case NP_DCV_UNSUPPORTED: return "UNSUPPORTED";
    case NP_DCV_BAD_PATH:    return "BAD_PATH";
    case NP_DCV_BAD_FORMAT:  return "BAD_FORMAT";
    case NP_DCV_BACKEND_FAIL:return "BACKEND_FAIL";
    case NP_DCV_TRUNCATED:   return "TRUNCATED";
    default:                return "UNKNOWN";
    }
}

const char *np_dcv_fmt_name(np_dcv_fmt_t f)
{
    switch (f) {
    case NP_DCV_FMT_MD:    return "md";
    case NP_DCV_FMT_HTML:  return "html";
    case NP_DCV_FMT_DOCX:  return "docx";
    case NP_DCV_FMT_ODT:   return "odt";
    case NP_DCV_FMT_PDF:   return "pdf";
    case NP_DCV_FMT_TXT:   return "txt";
    case NP_DCV_FMT_EPUB:  return "epub";
    case NP_DCV_FMT_CSV:   return "csv";
    case NP_DCV_FMT_XLSX:  return "xlsx";
    case NP_DCV_FMT_PPTX:  return "pptx";
    default:              return "";
    }
}

uint32_t np_dcv_fmt_bit(np_dcv_fmt_t f)
{
    if (f < 0 || f >= NP_DCV_FMT_COUNT) return 0;
    return 1u << (unsigned)f;
}

np_dcv_fmt_t np_dcv_fmt_from_ext(const char *path)
{
    const char *dot, *ext;
    if (!path) return NP_DCV_FMT_COUNT;
    dot = strrchr(path, '.');
    if (!dot || !dot[1]) return NP_DCV_FMT_COUNT;
    ext = dot + 1;
    /* skip directory separators: "dir.name/file" must not match */
    if (strchr(ext, '/') || strchr(ext, '\\')) return NP_DCV_FMT_COUNT;
    if (!dc_nicmp(ext, "md")  || !dc_nicmp(ext, "markdown")) return NP_DCV_FMT_MD;
    if (!dc_nicmp(ext, "htm") || !dc_nicmp(ext, "html"))    return NP_DCV_FMT_HTML;
    if (!dc_nicmp(ext, "docx")) return NP_DCV_FMT_DOCX;
    if (!dc_nicmp(ext, "odt"))  return NP_DCV_FMT_ODT;
    if (!dc_nicmp(ext, "pdf"))  return NP_DCV_FMT_PDF;
    if (!dc_nicmp(ext, "txt"))  return NP_DCV_FMT_TXT;
    if (!dc_nicmp(ext, "epub")) return NP_DCV_FMT_EPUB;
    if (!dc_nicmp(ext, "csv"))  return NP_DCV_FMT_CSV;
    if (!dc_nicmp(ext, "xlsx")) return NP_DCV_FMT_XLSX;
    if (!dc_nicmp(ext, "pptx")) return NP_DCV_FMT_PPTX;
    return NP_DCV_FMT_COUNT;
}

/* ------------------------------------------------------------------ */
/* sanitizers                                                          */
/* ------------------------------------------------------------------ */

/* Reject NUL-unsafe, control and shell/sep metacharacters.  Spaces and
 * drive/UNC separators stay legal because commands are argv vectors. */
static bool path_ok(const char *s)
{
    size_t i;
    if (!s || !s[0]) return false;
    for (i = 0; s[i]; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c == 0x7f) return false;
        if (strchr("|;&<>^`$\"'\n\r", (int)c)) return false;
    }
    return i < NP_DCV_PATH_CAP;
}

static bool plain_ok(const char *s, size_t cap)
{
    size_t i;
    if (!s) return false;
    for (i = 0; s[i]; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c == 0x7f) return false;
    }
    return i < cap;
}

/* Clean one config field: separator/control chars become '/'. */
static void clean_field(char *dst, size_t cap, const char *src)
{
    size_t i, o = 0;
    if (!src) { dst[0] = '\0'; return; }
    for (i = 0; src[i] && o + 1 < cap; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c < 0x20 || c == 0x7f || c == '|' || c == ';') c = '/';
        dst[o++] = (char)c;
    }
    dst[o] = '\0';
}

/* Remove control characters and embedded NUL hazards from backend output. */
static void clean_output(char *dst, size_t cap, const char *src)
{
    size_t i, o = 0;
    if (!src) { dst[0] = '\0'; return; }
    for (i = 0; src[i] && o + 1 < cap; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == '\r') continue;
        if (c < 0x20 || c == 0x7f) c = ' ';
        dst[o++] = (char)c;
    }
    dst[o] = '\0';
}

/* ------------------------------------------------------------------ */
/* registry                                                            */
/* ------------------------------------------------------------------ */

static void set_tpl(np_dcv_backend_t *b, int idx, const char *s)
{
    snprintf(b->argv_tpl[idx], NP_DCV_ARG_CAP, "%s", s);
}

static void set_alias(np_dcv_backend_t *b, np_dcv_fmt_t f, const char *s)
{
    if (f >= 0 && f < NP_DCV_FMT_COUNT)
        snprintf(b->fmt_alias[f], NP_DCV_FMT_ALIAS_CAP, "%s", s);
}

void np_dcv_registry_init(np_dcv_registry_t *r)
{
    np_dcv_backend_t p, l;
    int i;
    if (!r) return;
    memset(r, 0, sizeof(np_dcv_registry_t));

    /* pandoc: text/markdown centric, pdf via bundled LaTeX backend.
     * Format vocabulary: pandoc 3.x has no "md" reader/writer name (it is
     * "markdown") and writes plain text as "plain" (not "txt"); it has no
     * "txt" reader at all, so TXT is not in the input mask. */
    memset(&p, 0, sizeof p);
    snprintf(p.name, sizeof p.name, "%s", "pandoc");
    p.in_mask  = np_dcv_fmt_bit(NP_DCV_FMT_MD)  | np_dcv_fmt_bit(NP_DCV_FMT_HTML) |
                 np_dcv_fmt_bit(NP_DCV_FMT_DOCX)| np_dcv_fmt_bit(NP_DCV_FMT_ODT)  |
                 np_dcv_fmt_bit(NP_DCV_FMT_EPUB);
    p.out_mask = np_dcv_fmt_bit(NP_DCV_FMT_MD)  | np_dcv_fmt_bit(NP_DCV_FMT_HTML) |
                 np_dcv_fmt_bit(NP_DCV_FMT_DOCX)| np_dcv_fmt_bit(NP_DCV_FMT_ODT)  |
                 np_dcv_fmt_bit(NP_DCV_FMT_TXT) | np_dcv_fmt_bit(NP_DCV_FMT_EPUB)|
                 np_dcv_fmt_bit(NP_DCV_FMT_PDF);
    set_alias(&p, NP_DCV_FMT_MD,  "markdown");
    set_alias(&p, NP_DCV_FMT_TXT, "plain");
    set_tpl(&p, 0, "{exe}");
    set_tpl(&p, 1, "--from={in_fmt}");
    set_tpl(&p, 2, "--to={out_fmt}");
    set_tpl(&p, 3, "{in}");
    set_tpl(&p, 4, "--output={out}");
    p.argc = 5;
    snprintf(p.note, sizeof p.note, "%s", "PDF 需本机 LaTeX；默认禁用，需显式配置本机 pandoc 路径");

    /* LibreOffice headless: Office/OOXML centric. */
    memset(&l, 0, sizeof l);
    snprintf(l.name, sizeof l.name, "%s", "LibreOffice-headless");
    l.in_mask  = np_dcv_fmt_bit(NP_DCV_FMT_DOCX)| np_dcv_fmt_bit(NP_DCV_FMT_ODT)  |
                 np_dcv_fmt_bit(NP_DCV_FMT_XLSX)| np_dcv_fmt_bit(NP_DCV_FMT_PPTX) |
                 np_dcv_fmt_bit(NP_DCV_FMT_CSV) | np_dcv_fmt_bit(NP_DCV_FMT_HTML) |
                 np_dcv_fmt_bit(NP_DCV_FMT_TXT) | np_dcv_fmt_bit(NP_DCV_FMT_PDF);
    l.out_mask = np_dcv_fmt_bit(NP_DCV_FMT_DOCX)| np_dcv_fmt_bit(NP_DCV_FMT_ODT)  |
                 np_dcv_fmt_bit(NP_DCV_FMT_XLSX)| np_dcv_fmt_bit(NP_DCV_FMT_PPTX) |
                 np_dcv_fmt_bit(NP_DCV_FMT_CSV) | np_dcv_fmt_bit(NP_DCV_FMT_HTML) |
                 np_dcv_fmt_bit(NP_DCV_FMT_TXT) | np_dcv_fmt_bit(NP_DCV_FMT_PDF);
    set_tpl(&l, 0, "{exe}");
    set_tpl(&l, 1, "--headless");
    set_tpl(&l, 2, "--convert-to");
    set_tpl(&l, 3, "{out_fmt}");
    set_tpl(&l, 4, "--outdir");
    set_tpl(&l, 5, "{outdir}");
    set_tpl(&l, 6, "{in}");
    l.argc = 7;
    snprintf(l.note, sizeof l.note, "%s", "输出文件名由工具按 basename.扩展名 生成；核对实际产物路径");

    r->items[r->n++] = p;
    r->items[r->n++] = l;
    for (i = 2; i < NP_DCV_BACKENDS_MAX; i++)
        memset(&r->items[i], 0, sizeof(np_dcv_backend_t));
}

int np_dcv_find(const np_dcv_registry_t *r, const char *name)
{
    int i;
    if (!r || !name || !name[0]) return -1;
    for (i = 0; i < r->n && i < NP_DCV_BACKENDS_MAX; i++)
        if (!dc_nicmp(r->items[i].name, name)) return i;
    return -1;
}

bool np_dcv_set_exe(np_dcv_registry_t *r, const char *name,
                   const char *exe, const char *version)
{
    int idx;
    if (!r || !exe || !path_ok(exe)) return false;
    if (version && !plain_ok(version, NP_DCV_VER_CAP)) return false;
    idx = np_dcv_find(r, name);
    if (idx < 0) return false;
    snprintf(r->items[idx].exe, NP_DCV_PATH_CAP, "%s", exe);
    r->items[idx].version[0] = '\0';
    if (version) snprintf(r->items[idx].version, NP_DCV_VER_CAP, "%s", version);
    return true;
}

bool np_dcv_enable(np_dcv_registry_t *r, const char *name, bool on)
{
    int idx = np_dcv_find(r, name);
    if (!r || idx < 0) return false;
    if (on && !r->items[idx].exe[0]) return false;   /* no exe -> cannot enable */
    r->items[idx].enabled = on;
    return true;
}

/* ------------------------------------------------------------------ */
/* planning                                                            */
/* ------------------------------------------------------------------ */

static void parent_dir(const char *path, char *out, size_t cap)
{
    const char *slash = strrchr(path, '\\');
    const char *fwd   = strrchr(path, '/');
    const char *cut;
    if (!slash && !fwd) { snprintf(out, cap, "."); return; }
    cut = (!slash || !fwd) ? (slash ? slash : fwd)
                           : (slash > fwd ? slash : fwd);
    if (cut == path) { snprintf(out, cap, "%c", *cut); return; }
    if (snprintf(out, cap, "%.*s", (int)(cut - path), path) >= (int)cap)
        out[0] = '\0';
}

/* {in_fmt}/{out_fmt} expansion name: per-backend alias first (built-in
 * override for tools whose format vocabulary differs from our canonical
 * short names), then np_dcv_fmt_name(). */
static const char *fmt_disp(const np_dcv_backend_t *b, np_dcv_fmt_t f)
{
    if (b && f >= 0 && f < NP_DCV_FMT_COUNT && b->fmt_alias[f][0])
        return b->fmt_alias[f];
    return np_dcv_fmt_name(f);
}

/* Expand {exe}/{in}/{out}/{in_fmt}/{out_fmt}/{outdir} placeholders anywhere
 * inside one built-in token (e.g. "--from={in_fmt}").  Unknown placeholders
 * are left verbatim.  Returns false on truncation. */
static bool expand_token(const char *tok, const np_dcv_backend_t *b,
                         const char *src, const char *dst, np_dcv_fmt_t from,
                         np_dcv_fmt_t to, char *out, size_t cap)
{
    char dir[NP_DCV_PATH_CAP];
    size_t used = 0;
    const char *p;
    parent_dir(dst, dir, sizeof dir);
    for (p = tok; *p; ) {
        const char *val = NULL;
        if (*p == '{') {
            const char *end = strchr(p, '}');
            if (end) {
                size_t n = (size_t)(end - p + 1);
                if (n == 5 && !memcmp(p, "{exe}", 5))         val = b->exe;
                else if (n == 4 && !memcmp(p, "{in}", 4))     val = src;
                else if (n == 5 && !memcmp(p, "{out}", 5))    val = dst;
                else if (n == 8 && !memcmp(p, "{in_fmt}", 8)) val = fmt_disp(b, from);
                else if (n == 9 && !memcmp(p, "{out_fmt}", 9)) val = fmt_disp(b, to);
                else if (n == 8 && !memcmp(p, "{outdir}", 8)) val = dir;
            }
            if (val) {
                size_t vl = strlen(val);
                if (used + vl >= cap) return false;
                memcpy(out + used, val, vl);
                used += vl;
                p = end + 1;
                continue;
            }
        }
        if (used + 1 >= cap) return false;
        out[used++] = *p++;
    }
    out[used] = '\0';
    return true;
}

static bool same_path(const char *a, const char *b)
{
    return dc_nicmp(a, b) == 0;
}

static void degraded_note(char *note, size_t cap)
{
    static const char *s = "无可用本地转换器：降级为内置 XML/ZIP 解析（F2/F5），不执行外部进程";
    if (note && cap) snprintf(note, cap, "%s", s);
}

np_dcv_status_t np_dcv_plan(const np_dcv_registry_t *r, const char *src,
                          np_dcv_fmt_t to, const char *dst,
                          const char *backend_name,
                          np_dcv_job_t *job, char *note, size_t note_cap)
{
    np_dcv_job_t tmp;
    np_dcv_fmt_t from;
    uint32_t want_in, want_out;
    int idx = -1, i, j;
    const np_dcv_backend_t *b;

    if (!r || !src || !dst || !job) return NP_DCV_BAD_PATH;
    if (note && note_cap) note[0] = '\0';
    if (!path_ok(src) || !path_ok(dst)) return NP_DCV_BAD_PATH;
    if (same_path(src, dst)) return NP_DCV_BAD_PATH;
    from = np_dcv_fmt_from_ext(src);
    if (from == NP_DCV_FMT_COUNT) return NP_DCV_BAD_FORMAT;
    if (to < 0 || to >= NP_DCV_FMT_COUNT) return NP_DCV_BAD_FORMAT;
    want_in = np_dcv_fmt_bit(from);
    want_out = np_dcv_fmt_bit(to);

    if (backend_name && backend_name[0]) {
        idx = np_dcv_find(r, backend_name);
        if (idx < 0) return NP_DCV_NO_BACKEND;
    } else {
        for (i = 0; i < r->n && i < NP_DCV_BACKENDS_MAX; i++) {
            const np_dcv_backend_t *c = &r->items[i];
            if (!c->enabled || !c->exe[0]) continue;
            if ((c->in_mask & want_in) && (c->out_mask & want_out)) {
                idx = i; break;
            }
        }
        if (idx < 0) { degraded_note(note, note_cap); return NP_DCV_DEGRADED; }
    }

    b = &r->items[idx];
    if (!b->enabled || !b->exe[0]) {
        degraded_note(note, note_cap);
        return NP_DCV_DEGRADED;
    }
    if (!(b->in_mask & want_in) || !(b->out_mask & want_out))
        return NP_DCV_UNSUPPORTED;

    memset(&tmp, 0, sizeof tmp);
    tmp.backend = idx;
    tmp.from = from;
    tmp.to = to;
    snprintf(tmp.src, NP_DCV_PATH_CAP, "%s", src);
    snprintf(tmp.dst, NP_DCV_PATH_CAP, "%s", dst);
    tmp.argc = b->argc;
    if (tmp.argc <= 0 || tmp.argc > NP_DCV_ARGV_MAX) return NP_DCV_TRUNCATED;
    for (j = 0; j < tmp.argc; j++)
        if (!expand_token(b->argv_tpl[j], b, src, dst, from, to,
                          tmp.argv[j], NP_DCV_ARG_CAP)) return NP_DCV_TRUNCATED;
    snprintf(tmp.provenance, sizeof tmp.provenance, "%s %s | %s",
             b->name, b->version[0] ? b->version : "version=unknown", b->exe);

    *job = tmp;                 /* only after every gate passed */
    return NP_DCV_OK;
}

/* ------------------------------------------------------------------ */
/* execution                                                           */
/* ------------------------------------------------------------------ */

np_dcv_status_t np_dcv_run(const np_dcv_job_t *job, np_dcv_run_fn fn, void *user,
                         np_dcv_result_t *out)
{
    char raw[NP_DCV_OUT_CAP];
    const char *av[NP_DCV_ARGV_MAX];
    int ec = -1, i;
    np_dcv_result_t tmp;
    bool ok;

    if (!job || !out) return NP_DCV_BAD_PATH;
    if (!fn) return NP_DCV_NO_BACKEND;
    if (job->argc < 0 || job->argc > NP_DCV_ARGV_MAX) return NP_DCV_BAD_PATH;
    for (i = 0; i < job->argc; i++) av[i] = job->argv[i];
    memset(raw, 0, sizeof raw);
    memset(&tmp, 0, sizeof tmp);
    ok = fn(av, job->argc, raw, sizeof raw, &ec, user);
    tmp.exit_code = ec;
    clean_output(tmp.out, sizeof tmp.out, raw);
    if (!ok || ec != 0) {
        tmp.status = NP_DCV_BACKEND_FAIL;
        snprintf(tmp.note, sizeof tmp.note,
                 "本地转换进程失败（exit=%d），保留内置 XML/ZIP 解析路径", ec);
        tmp.job.backend = -1;
    } else {
        tmp.status = NP_DCV_OK;
        tmp.job = *job;
        snprintf(tmp.note, sizeof tmp.note, "候选结果·待确认；源文件未被改写");
    }
    *out = tmp;
    return tmp.status;
}

/* ------------------------------------------------------------------ */
/* rendering                                                           */
/* ------------------------------------------------------------------ */

bool np_dcv_job_render(const np_dcv_job_t *job, char *out, size_t cap)
{
    char buf[2048];
    size_t used = 0;
    int n, i;
    if (!job || !out || cap == 0) return false;
    n = snprintf(buf + used, sizeof buf - used, "%s -> %s | %s | ",
                 job->src, job->dst, np_dcv_fmt_name(job->to));
    if (n < 0 || (size_t)n >= sizeof buf - used) return false;
    used += (size_t)n;
    for (i = 0; i < job->argc && i < NP_DCV_ARGV_MAX; i++) {
        n = snprintf(buf + used, sizeof buf - used, "[%s] ", job->argv[i]);
        if (n < 0 || (size_t)n >= sizeof buf - used) return false;
        used += (size_t)n;
    }
    n = snprintf(buf + used, sizeof buf - used, "| %s", job->provenance);
    if (n < 0 || (size_t)n >= sizeof buf - used) return false;
    used += (size_t)n;
    if (used >= cap) return false;
    memcpy(out, buf, used + 1);
    return true;
}

bool np_dcv_render(const np_dcv_result_t *r, char *out, size_t cap)
{
    char buf[4096];
    int n;
    if (!r || !out || cap == 0) return false;
    n = snprintf(buf, sizeof buf, "[%s] %s\nexit=%d | %s\n%s",
                 np_dcv_status_name(r->status), r->note, r->exit_code,
                 r->job.provenance[0] ? r->job.provenance : "(no backend)",
                 r->out[0] ? r->out : "(no output)");
    if (n < 0 || (size_t)n >= sizeof buf || (size_t)n >= cap) return false;
    memcpy(out, buf, (size_t)n + 1);
    return true;
}

/* ------------------------------------------------------------------ */
/* persistence                                                         */
/* ------------------------------------------------------------------ */

bool np_dcv_registry_save(const np_dcv_registry_t *r, char *out, size_t cap)
{
    char buf[NP_DCV_SAVE_CAP];
    size_t used = 0;
    int i, n;
    if (!r || !out || cap == 0) return false;
    for (i = 0; i < r->n && i < NP_DCV_BACKENDS_MAX; i++) {
        const np_dcv_backend_t *b = &r->items[i];
        char name[NP_DCV_NAME_CAP], exe[NP_DCV_PATH_CAP];
        char ver[NP_DCV_VER_CAP], note[NP_DCV_NOTE_CAP];
        clean_field(name, sizeof name, b->name);
        clean_field(exe, sizeof exe, b->exe);
        clean_field(ver, sizeof ver, b->version);
        clean_field(note, sizeof note, b->note);
        n = snprintf(buf + used, sizeof buf - used, "%s%s|%s|%s|%d|%s",
                     i ? ";" : "", name, exe, ver, b->enabled ? 1 : 0, note);
        if (n < 0 || (size_t)n >= sizeof buf - used) return false;
        used += (size_t)n;
    }
    if (used >= cap) return false;
    memcpy(out, buf, used + 1);
    return true;
}

bool np_dcv_registry_load(np_dcv_registry_t *r, const char *s)
{
    np_dcv_registry_t tmp;
    char rec[NP_DCV_SAVE_CAP];
    size_t pos = 0;
    if (!r || !s) return false;
    np_dcv_registry_init(&tmp);
    if (!s[0]) return false;
    while (pos < strlen(s)) {
        size_t end = pos, rlen, i;
        char *f[5], *p;
        int nf = 0, idx, on;
        char name[NP_DCV_NAME_CAP], exe[NP_DCV_PATH_CAP];
        char ver[NP_DCV_VER_CAP], note[NP_DCV_NOTE_CAP];

        while (s[end] && s[end] != ';') end++;
        rlen = end - pos;
        if (rlen == 0 || rlen >= sizeof rec) return false;
        memcpy(rec, s + pos, rlen);
        rec[rlen] = '\0';
        if (s[end] && !s[end + 1]) return false;   /* trailing ';' rejected */
        pos = end + (s[end] ? 1 : 0);   /* skip ';' if present */

        /* split into exactly 5 '|'-separated fields, in place */
        f[nf++] = rec;
        for (p = rec; *p && nf < 5; p++) {
            if (*p == '|') {
                *p = '\0';
                f[nf++] = p + 1;
            }
        }
        if (nf != 5) return false;
        for (i = 0; i < 5; i++)
            if (strchr(f[i], '|')) return false;   /* field 6+ */

        clean_field(name, sizeof name, f[0]);
        clean_field(exe, sizeof exe, f[1]);
        clean_field(ver, sizeof ver, f[2]);
        clean_field(note, sizeof note, f[4]);
        if (!name[0]) return false;
        idx = np_dcv_find(&tmp, name);
        if (idx < 0) return false;
        if (strcmp(f[3], "0") && strcmp(f[3], "1")) return false;
        on = (f[3][0] == '1');
        if (on && !exe[0]) return false;           /* enabled without exe -> reject */
        if (exe[0] && !path_ok(exe)) return false;
        if (!plain_ok(ver, sizeof ver)) return false;
        snprintf(tmp.items[idx].exe, NP_DCV_PATH_CAP, "%s", exe);
        snprintf(tmp.items[idx].version, NP_DCV_VER_CAP, "%s", ver);
        snprintf(tmp.items[idx].note, NP_DCV_NOTE_CAP, "%s", note);
        tmp.items[idx].enabled = (on && exe[0] != '\0');
    }
    *r = tmp;                            /* all-or-nothing */
    return true;
}
