#ifndef NP_DCVPROBE_H
#define NP_DCVPROBE_H

/*
 * np_dcvprobe.h - local backend discovery for np_docconv (S3 tail item).
 *
 * Purpose: answer "is pandoc / LibreOffice-headless actually installed on
 * this machine?" without spawning a process, touching the network or
 * installing anything.  Discovery only *suggests* a default exe path and a
 * degraded-mode note; nothing is executed and no configuration is changed
 * until np_dcvp_apply() is called explicitly per backend.
 *
 * Boundary (same injected-callback pattern as np_docconv):
 *  - UI-free pure C99.  Two injected probes: a file-existence predicate and
 *    a PATH search that returns the first hit's full path (caller decides
 *    how to search; this module never reads env vars itself);
 *  - candidates per backend are built-in and CANNOT come from config;
 *  - every PATH-search result passes a character gate (quotes, pipes,
 *    semicolons, control characters and other shell-ish bytes are rejected)
 *    before being reported;
 *  - a miss always carries an explicit degraded note pointing at the
 *    built-in XML/ZIP path (F2/F5) - never a silent "not available";
 *  - apply() is opt-in per backend, refuses to clobber a manually
 *    configured exe and leaves version empty (honest: no --version run).
 *
 * Pure C99, UI-free, no spawn, no network, no writes.
 */
#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stddef.h>

#include "np_docconv.h"     /* path/name/note caps + registry types */

/* Injected probes.  fe: does this path exist (read-only predicate)?
 * ps: search the machine's PATH for `name`; on hit copy the full path into
 * out and return true.  Either may be NULL - probing then degrades
 * gracefully (candidate set shrinks, never crashes). */
typedef bool (*np_dcvp_exists_fn)(const char *path, void *user);
typedef bool (*np_dcvp_search_fn)(const char *name, char *out, size_t cap,
                                  void *user);

typedef enum {
    NP_DCVP_HIT_NONE = 0,
    NP_DCVP_HIT_PATH,        /* injected PATH search returned the exe      */
    NP_DCVP_HIT_KNOWN_DIR    /* found in a built-in common install dir      */
} np_dcvp_origin_t;

typedef struct {
    char            backend[NP_DCV_NAME_CAP];
    bool            found;
    np_dcvp_origin_t origin;
    char            exe[NP_DCV_PATH_CAP];
    char            note[NP_DCV_NOTE_CAP];  /* hit: origin; miss: degraded
                                             * reason + fallback pointer   */
} np_dcvp_hit_t;

typedef struct {
    int           n;
    np_dcvp_hit_t items[NP_DCV_BACKENDS_MAX];
} np_dcvp_result_t;

/* Probe every backend in the registry, in order.  Registry entries are not
 * modified; output order matches registry order so callers can zip them.
 * Returns false only for invalid args (NULL registry/result).  A NULL
 * callback is legal and just narrows discovery. */
bool np_dcvp_probe(const np_dcv_registry_t *r,
                   np_dcvp_exists_fn fe, np_dcvp_search_fn ps, void *user,
                   np_dcvp_result_t *out);

/* Opt-in: copy the probed exe into the named backend and enable it.
 * Refuses when: hit not found, backend unknown, or the backend already has
 * a manually configured exe that differs from the probe (never clobber).
 * Version is left empty - probing never runs the tool. */
bool np_dcvp_apply(np_dcv_registry_t *r, const np_dcvp_result_t *res,
                   const char *backend_name);

/* Probe one auxiliary tool by name (e.g. "pdflatex" for pandoc's PDF
 * backend) without a registry entry.  Same candidate table and character
 * gates as the registry loop.  The result is display-only: apply() has no
 * backend to configure and will refuse auxiliary names.  Returns false
 * only for invalid args. */
bool np_dcvp_probe_tool(const char *name,
                        np_dcvp_exists_fn fe, np_dcvp_search_fn ps,
                        void *user, np_dcvp_hit_t *out);

/* Character gate shared with callers that want to pre-validate a path
 * before feeding it to np_dcv_set_exe.  Rejects empty strings, shell-ish
 * metacharacters (" ' ` $ | & ; < >), control characters and leading or
 * trailing whitespace. */
bool np_dcvp_path_clean(const char *s);

#ifdef __cplusplus
}
#endif
#endif
