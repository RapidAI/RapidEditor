#ifndef NP_X3CHECK_H
#define NP_X3CHECK_H

/*
 * np_x3check.h - X3 search-source configuration checklist (UI-free).
 *
 * Purpose: before a user points a custom X3 source at a real provider,
 * answer "will this config actually work, and what is still missing?"
 * with a per-item report and example formats - without ever touching the
 * network or the registry, and without embedding any real credentials.
 *
 * Boundary:
 *  - UI-free pure C99; read-only over np_x3_source_t;
 *  - every check is local string/range logic; the only cross-module call
 *    is np_x3_host_allowed / np_sp_looks_like_secret (same gates the
 *    search path uses, so "check says OK" implies "search can pass");
 *  - three severities: PASS / WARN (search may still work) / BLOCK
 *    (search is guaranteed to reject this source);
 *  - no secret material is echoed: if auth_ref looks like a plaintext
 *    key, the detail names the problem, never the value.
 */
#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stddef.h>

#include "np_skillsearch.h"     /* np_x3_source_t + gate primitives */

#define NP_X3C_ITEM_CAP   48
#define NP_X3C_DETAIL_CAP 176
#define NP_X3C_ITEMS_MAX  6

typedef enum {
    NP_X3C_PASS = 0,    /* ready                                         */
    NP_X3C_WARN,        /* works, but should be fixed                    */
    NP_X3C_BLOCK        /* search will reject this source as configured  */
} np_x3c_sev_t;

typedef struct {
    char         item[NP_X3C_ITEM_CAP];
    np_x3c_sev_t sev;
    bool         ok;                    /* sev == NP_X3C_PASS            */
    char         detail[NP_X3C_DETAIL_CAP]; /* pass note / problem +
                                             * example format, no secrets */
} np_x3c_item_t;

typedef struct {
    int  n;
    bool ready;                         /* no BLOCK item                 */
    np_x3c_item_t items[NP_X3C_ITEMS_MAX];
} np_x3c_report_t;

const char *np_x3c_sev_name(np_x3c_sev_t s);

/* Check one source.  Read-only; never touches network or registry.
 * Items (in order): endpoint 模板 / endpoint 地址 / 域名白名单同源 /
 * 密钥引用形态 / 超时与优先级 / 启用与凭据。 */
void np_x3c_check_source(const np_x3_source_t *s, np_x3c_report_t *out);

/* Render one source's report as lines prefixed with the severity glyph.
 * Returns false on insufficient capacity, leaving out untouched. */
bool np_x3c_render(const np_x3c_report_t *r, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
#endif
