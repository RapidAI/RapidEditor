#ifndef NP_F5PATH_H
#define NP_F5PATH_H

/*
 * np_f5path.h - F5: format path syntax + evidence read-back.
 *
 * Fills the gap left by B5: np_citation.h defines the protocol and the
 * injected reader, but nothing parses a *format* path into a byte range.
 * Three syntaxes are accepted (all normalised, all fail-closed):
 *
 *   /word/document.xml#/w:document[0]/w:body[0]/w:tbl[1]
 *       OOXML part + strict parent/child tag path with sibling indices.
 *       This is exactly the path shape emitted by F2 (np_ooxml.c).
 *   Sheet1!B3   or   'My Sheet'!XFD1048576
 *       sheet!cell (A1..XFD1048576, Excel bounds).
 *   12.3.4      or   db.table.12.col.3.row.4
 *       table.col.row (all 1-based).
 *
 * Locate works on a caller-supplied in-memory copy of the local source
 * text; read-back re-reads that copy and CRC32-hashes it.  No excerpt is
 * ever trusted from a model, no file I/O and no network happens here.
 * Any invalid syntax, out-of-range index, missing node or hash mismatch
 * returns false and leaves outputs untouched.
 *
 * Pure C99, UI-free, no writes, no spawn.
 */
#ifdef __cplusplus
extern "C" {
#endif

#include "np_citation.h"
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#define NP_F5_PART_CAP     200
#define NP_F5_SHEET_CAP    64
#define NP_F5_TAG_CAP      48
#define NP_F5_NODES_MAX    24
#define NP_F5_PATH_CAP     256    /* == np_citation_t.path */
#define NP_F5_EXCERPT_CAP  512
#define NP_F5_STEP_MAX     1000000u

typedef enum {
    NP_F5_XML = 0,               /* part#/tag[i]/tag[j] */
    NP_F5_SHEET,                 /* Sheet!Cell */
    NP_F5_TABLE                  /* table.col.row */
} np_f5_kind_t;

typedef struct {
    np_f5_kind_t kind;
    char     part[NP_F5_PART_CAP];              /* XML part path (may start '/')  */
    char     sheet[NP_F5_SHEET_CAP];            /* sheet name, no quotes          */
    char     tags[NP_F5_NODES_MAX][NP_F5_TAG_CAP];
    int      idx[NP_F5_NODES_MAX];              /* 0-based sibling index per step */
    int      ntags;
    unsigned table, col, row;                   /* table path, 1-based            */
    unsigned cell_col, cell_row;                /* sheet cell, 1-based            */
} np_f5_path_t;

typedef struct {
    size_t   start, end;       /* [start,end) byte range in source text */
    unsigned line, col;        /* 1-based location of start             */
} np_f5_range_t;

/* Parse one of the three syntaxes.  Rejects trailing junk and any field
 * that cannot fit the fixed caps. */
bool np_f5_parse(const char *s, np_f5_path_t *out);

/* Canonical rendering: XML always emits '/tag[i]' for every step;
 * sheet quoted only when needed; table emits plain 'T.C.R'. */
bool np_f5_format(const np_f5_path_t *p, char *buf, size_t cap);

/* Build a B5 NP_CITE_STRUCT citation for a file + path syntax. */
bool np_f5_make_citation(const char *file, const char *syntax,
                         np_citation_t *out);

/* Locate the path in the caller's in-memory source text. */
bool np_f5_locate(const np_f5_path_t *p, const char *text, size_t len,
                  np_f5_range_t *out);

/* Local read-back of [start,end); refuses partial/truncated excerpts. */
bool np_f5_readback(const char *text, size_t len, const np_f5_range_t *r,
                    char *excerpt, size_t cap, uint32_t *out_hash);

/* End-to-end verify a B5 STRUCT citation against local text: parse path,
 * locate, read back, compare excerpt_hash when bound. */
bool np_f5_verify(const np_citation_t *c, const char *text, size_t len,
                  np_f5_range_t *out_range, char *excerpt, size_t cap,
                  uint32_t *out_hash);

const char *np_f5_kind_name(np_f5_kind_t kind);

#ifdef __cplusplus
}
#endif
#endif /* NP_F5PATH_H */
