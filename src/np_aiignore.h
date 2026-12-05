#ifndef NP_AIIGNORE_H
#define NP_AIIGNORE_H

/*
 * np_aiignore.h - single implementation of workspace .aiignore rules.
 *
 * Supported syntax:
 *   # comment          ignored
 *   dir/               directory only, any depth
 *   *.ext              suffix match on the basename
 *   name               basename match at any depth
 *   path/to/file       relative path match (or suffix at a path boundary)
 *   *  ?               wildcards ('?' = exactly one character)
 *
 * Paths and patterns are normalized to '/' and lowercased, so Windows and
 * POSIX scans agree. The loader caches by workspace root + file mtime.
 *
 * Pure C99, no CUI / network dependency.
 */
#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <time.h>

typedef struct np_aiignore np_aiignore_t;

/* IO hooks. Defaults are fopen/stat. The Windows UI injects UTF-8-aware
 * variants so Chinese workspace paths work; the model layer itself stays
 * pure C99 and testable without platform headers. */
typedef FILE *(*np_aiignore_fopen_fn)(const char *path, const char *mode,
                                      void *user);
typedef time_t (*np_aiignore_mtime_fn)(const char *path, void *user);

#define NP_AIIGNORE_MAX 160
#define NP_AIIGNORE_PATH_CAP 4096

np_aiignore_t *np_aiignore_create(void);
void np_aiignore_destroy(np_aiignore_t *ig);

void np_aiignore_set_io(np_aiignore_t *ig,
                        np_aiignore_fopen_fn fopen_fn,
                        np_aiignore_mtime_fn mtime_fn,
                        void *user);

/* Reload <root>/.aiignore if the root changed or the file was edited.
 * Returns true when the instance is usable (including "no rules"). */
bool np_aiignore_load(np_aiignore_t *ig, const char *root);

/* Replace rules from a line-separated text buffer. Used by tests and by the
 * S0 context engine, which receives patterns as text. */
bool np_aiignore_set_patterns(np_aiignore_t *ig, const char *patterns_text);

size_t np_aiignore_count(const np_aiignore_t *ig);

/* Match an already-relative path (or basename). */
bool np_aiignore_matches(const np_aiignore_t *ig, const char *path, bool is_dir);

/* Match a directory entry: <dir> is relative to <root>, <name> is the entry. */
bool np_aiignore_check(const np_aiignore_t *ig, const char *root,
                       const char *dir, const char *name, bool is_dir);

#ifdef __cplusplus
}
#endif
#endif /* NP_AIIGNORE_H */
