#ifndef NP_DOCCONV_H
#define NP_DOCCONV_H

/*
 * np_docconv.h - local document conversion bridge (optional, S3 tail item).
 *
 * Blueprint (AI原生文本与二进制编辑器_复审版.html, tool table + S3 exit):
 *   "pandoc / LibreOffice headless - 文档格式转换辅助（格式轨）"
 *   "按需、可选、后台安装；仅本地进程转换"
 *   "不可用 -> 只用内置 XML/ZIP 解析"
 *
 * Boundary (same injected-callback pattern as DC1 np_decomp.h):
 *  - UI-free pure C99.  This module never spawns a process, never touches
 *    the network and never reads the document bytes.  It only builds an
 *    argv vector and delegates execution to an injected callback;
 *  - commands are argv tokens, never a shell string, so no shell
 *    metacharacter can be interpreted.  The argv template is built in and
 *    CANNOT be changed by the persisted config - config stores exe path,
 *    version and enable flag only;
 *  - every backend is disabled by default with an empty exe path until the
 *    user explicitly configures a locally installed tool.  If no usable
 *    backend exists, planning returns NP_DCV_DEGRADED with an explicit note
 *    pointing to the built-in XML/ZIP path (F2/F5).  Nothing is executed;
 *  - backend output is untrusted: sanitized and bounded.  Results are
 *    labelled candidate/pending-confirmation; the source file is never
 *    overwritten (dst must differ from src).
 *
 * Pure C99, UI-free, no writes, no spawn, no network.
 */
#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NP_DCV_PATH_CAP      260
#define NP_DCV_NAME_CAP      48
#define NP_DCV_VER_CAP       32
#define NP_DCV_NOTE_CAP      160
#define NP_DCV_ARG_CAP       280
#define NP_DCV_ARGV_MAX      12
#define NP_DCV_OUT_CAP       2048
#define NP_DCV_BACKENDS_MAX  8
#define NP_DCV_SAVE_CAP      6144
#define NP_DCV_FMT_ALIAS_CAP 16

typedef enum {
    NP_DCV_OK = 0,          /* plan/run succeeded                            */
    NP_DCV_DEGRADED,        /* no usable backend -> use built-in XML/ZIP     */
    NP_DCV_NO_BACKEND,      /* named backend missing / no execution callback*/
    NP_DCV_UNSUPPORTED,     /* format pair not in backend capability matrix  */
    NP_DCV_BAD_PATH,        /* empty/illegal path or src == dst              */
    NP_DCV_BAD_FORMAT,      /* unknown format or unrecognised extension      */
    NP_DCV_BACKEND_FAIL,    /* injected callback failed / non-zero exit      */
    NP_DCV_TRUNCATED        /* input would not fit fixed caps                */
} np_dcv_status_t;

typedef enum {
    NP_DCV_FMT_MD = 0,
    NP_DCV_FMT_HTML,
    NP_DCV_FMT_DOCX,
    NP_DCV_FMT_ODT,
    NP_DCV_FMT_PDF,
    NP_DCV_FMT_TXT,
    NP_DCV_FMT_EPUB,
    NP_DCV_FMT_CSV,
    NP_DCV_FMT_XLSX,
    NP_DCV_FMT_PPTX,
    NP_DCV_FMT_COUNT
} np_dcv_fmt_t;

/* Backend descriptor.  argv_tpl holds built-in tokens only; config load
 * never touches it.  {in}/{out}/{outdir}/{in_fmt}/{out_fmt} are expanded
 * at plan time.  exe replaces token 0.  fmt_alias is a built-in per-backend
 * display-name override for {in_fmt}/{out_fmt} expansion (e.g. pandoc wants
 * "markdown"/"plain", not "md"/"txt"); config load never touches it either.
 * Empty alias entries fall back to np_dcv_fmt_name(). */
typedef struct {
    char     name[NP_DCV_NAME_CAP];
    char     exe[NP_DCV_PATH_CAP];
    char     version[NP_DCV_VER_CAP];
    uint32_t in_mask, out_mask;
    char     argv_tpl[NP_DCV_ARGV_MAX][NP_DCV_ARG_CAP];
    char     fmt_alias[NP_DCV_FMT_COUNT][NP_DCV_FMT_ALIAS_CAP];
    int      argc;
    bool     enabled;
    char     note[NP_DCV_NOTE_CAP];
} np_dcv_backend_t;

typedef struct {
    int n;
    np_dcv_backend_t items[NP_DCV_BACKENDS_MAX];
} np_dcv_registry_t;

typedef struct {
    int           backend;             /* index into registry            */
    np_dcv_fmt_t   from, to;
    char          src[NP_DCV_PATH_CAP];
    char          dst[NP_DCV_PATH_CAP];
    char          argv[NP_DCV_ARGV_MAX][NP_DCV_ARG_CAP];
    int           argc;
    char          provenance[NP_DCV_NAME_CAP + NP_DCV_VER_CAP + 64];
} np_dcv_job_t;

typedef struct {
    np_dcv_status_t status;
    np_dcv_job_t    job;                /* valid when status == NP_DCV_OK    */
    char           out[NP_DCV_OUT_CAP]; /* sanitized backend output         */
    int            exit_code;
    char           note[NP_DCV_NOTE_CAP];
} np_dcv_result_t;

/* Injected process adapter.  Receives a fully expanded argv vector (never
 * a shell string), writes bounded stdout/stderr into out, reports exit code.
 * user is adapter-owned state (process table / timeout / working dir).
 * Return true only when the tool itself reported success. */
typedef bool (*np_dcv_run_fn)(const char *const *argv, int argc,
                             char *out, size_t cap, int *exit_code,
                             void *user);

/* ---- queries ---- */
const char   *np_dcv_status_name(np_dcv_status_t s);
const char   *np_dcv_fmt_name(np_dcv_fmt_t f);
np_dcv_fmt_t   np_dcv_fmt_from_ext(const char *path);   /* NP_DCV_FMT_COUNT if unknown */
uint32_t      np_dcv_fmt_bit(np_dcv_fmt_t f);           /* 1u << f, 0 if invalid      */

/* ---- registry ---- */
/* Installs two built-in descriptors (pandoc, LibreOffice-headless), both
 * disabled with empty exe path until explicitly configured. */
void          np_dcv_registry_init(np_dcv_registry_t *r);
int           np_dcv_find(const np_dcv_registry_t *r, const char *name);
bool          np_dcv_set_exe(np_dcv_registry_t *r, const char *name,
                            const char *exe, const char *version);
bool          np_dcv_enable(np_dcv_registry_t *r, const char *name, bool on);
/* Case-insensitive name match.  Rejects illegal path/version characters and
 * refuses to enable a descriptor with an empty exe path. */

/* ---- planning / execution ---- */
/* backend_name may be NULL (auto: first enabled+configured backend that
 * supports src->to).  On any rejection job/note are left untouched.
 * NP_DCV_DEGRADED carries the built-in XML/ZIP fallback note. */
np_dcv_status_t np_dcv_plan(const np_dcv_registry_t *r, const char *src,
                          np_dcv_fmt_t to, const char *dst,
                          const char *backend_name,
                          np_dcv_job_t *job, char *note, size_t note_cap);

/* Executes a previously planned job through the injected callback.  A NULL
 * callback returns NP_DCV_NO_BACKEND without touching out.  Backend output
 * is sanitized (control chars, embedded NUL) before being stored. */
np_dcv_status_t np_dcv_run(const np_dcv_job_t *job, np_dcv_run_fn fn, void *user,
                         np_dcv_result_t *out);

/* Rendering (both fail on insufficient capacity, leaving out untouched). */
bool          np_dcv_job_render(const np_dcv_job_t *job, char *out, size_t cap);
bool          np_dcv_render(const np_dcv_result_t *r, char *out, size_t cap);

/* ---- persistence (single line, config.ini key "doccv") ---- */
/* Only mutable fields are stored: name|exe|version|enabled|note.
 * argv templates and masks are restored from the built-ins on load; a
 * tampered template in config is therefore impossible.  Any malformed
 * record rejects the whole line and leaves the registry untouched. */
bool          np_dcv_registry_save(const np_dcv_registry_t *r,
                                  char *out, size_t cap);
bool          np_dcv_registry_load(np_dcv_registry_t *r, const char *s);

#ifdef __cplusplus
}
#endif
#endif
