/* np_context.c - A2 three-track context engine (see header). */
#include "np_context.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>

np_ctx_budget_t np_ctx_default_budget(void) {
    np_ctx_budget_t b;
    b.max_chars = 24000;   /* ~6k tokens */
    b.max_bytes = 4096;    /* binary byte window */
    b.max_paths = 24;
    b.align_bytes = 16;
    return b;
}

/* ---------------- .aiignore ---------------- */
/* The rules live in np_aiignore.c so the UI and the context engine share
 * one implementation. These three wrappers keep the S0 API intact. */

np_ignore_t *np_ignore_create(const char *patterns_text) {
    np_aiignore_t *ig = np_aiignore_create();
    if (ig && !np_aiignore_set_patterns(ig, patterns_text)) {
        np_aiignore_destroy(ig);
        ig = NULL;
    }
    return ig;
}

void np_ignore_destroy(np_ignore_t *ig) { np_aiignore_destroy(ig); }

bool np_ignore_matches(const np_ignore_t *ig, const char *path) {
    return np_aiignore_matches(ig, path, false);
}

/* ---------------- track-specific limits ---------------- */
size_t np_ctx_text_limit(size_t len, size_t max_chars) {
    /* Hard char/token-proxy cap. The UI shows the exact cut position in the
     * audit summary; callers that need newline alignment can pre-segment. */
    return len < max_chars ? len : max_chars;
}

size_t np_ctx_binary_limit(size_t len, size_t max_bytes, size_t align) {
    if (align == 0) align = 16;
    if (len <= max_bytes) return len;
    size_t cut = max_bytes - (max_bytes % align);
    return cut;
}

/* Prefer a semantic cut for text/format tracks: the last newline or
 * whitespace in a small look-back window, and never a UTF-8 continuation
 * byte. Binary tracks keep their 16-byte aligned byte window instead. */
static size_t text_semantic_boundary(const char *s, size_t keep) {
    if (!s || keep == 0) return 0;
    size_t win = keep < 64 ? keep : 64;
    for (size_t i = keep; i > keep - win; --i)
        if (s[i - 1] == '\n' || s[i - 1] == '\r') return i;
    for (size_t i = keep; i > keep - win; --i)
        if (s[i - 1] == ' ' || s[i - 1] == '\t') return i;
    size_t i = keep;
    /* A lead byte as the last kept byte means an incomplete UTF-8 sequence. */
    if (((unsigned char)s[i - 1] & 0xC0) == 0xC0) --i;
    while (i > 0 && ((unsigned char)s[i] & 0xC0) == 0x80) --i;
    return i;
}

/* ---------------- context build ---------------- */
/* Append a line to the bounded audit buffer without strncat (avoids MSVC
 * C4996 and is correct on all C99 toolchains). */
static void audit_append(char *dst, size_t cap, const char *line) {
    size_t used = strlen(dst);
    if (used + 1 >= cap) return;
    size_t room = cap - used - 1;
    size_t n = strlen(line);
    if (n > room) n = room;
    memcpy(dst + used, line, n);
    dst[used + n] = '\0';
}

bool np_ctx_build(const np_ctx_fragment_t *frags, size_t nfrags,
                  const np_ctx_budget_t *budget_in, const np_ignore_t *ig,
                  char **out_text, size_t *out_len, np_ctx_audit_t *audit) {
    if (!out_text || !out_len) return false;
    *out_text = NULL; *out_len = 0;
    np_ctx_budget_t b = budget_in ? *budget_in : np_ctx_default_budget();

    if (audit) memset(audit, 0, sizeof(*audit));
    if (audit) snprintf(audit->audit, sizeof(audit->audit), "Context pack:\n");

    /* combined buffer with a modest starting capacity */
    size_t cap = 4096, used = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) return false;

    size_t total_budget = b.max_chars;  /* overall combined cap (token proxy) */
    for (size_t i = 0; i < nfrags; ++i) {
        const np_ctx_fragment_t *f = &frags[i];
        if (!f || !f->text) continue;
        if (np_ignore_matches(ig, f->source)) {
            if (audit) {
                audit->fragments_ignored++;
                char line[512];
                snprintf(line, sizeof(line), "  [ignored] %s (.aiignore)\n", f->source);
                audit_append(audit->audit, sizeof(audit->audit), line);
            }
            continue;
        }
        size_t keep = f->len;
        if (f->track == NP_TRACK_TEXT) {
            keep = np_ctx_text_limit(f->len, b.max_chars);
        } else if (f->track == NP_TRACK_BINARY) {
            keep = np_ctx_binary_limit(f->len, b.max_bytes, b.align_bytes);
        } else if (f->track == NP_TRACK_FORMAT) {
            /* format fragments are already path-scoped; cap chars as a proxy */
            keep = np_ctx_text_limit(f->len, b.max_chars);
        }
        /* combined overall budget */
        if (used + keep > total_budget) keep = used < total_budget ? total_budget - used : 0;
        if (keep < f->len &&
            (f->track == NP_TRACK_TEXT || f->track == NP_TRACK_FORMAT))
            keep = text_semantic_boundary(f->text, keep);
        bool truncated = keep < f->len;
        if (truncated && audit) {
            audit->fragments_truncated++;
            audit->bytes_dropped += f->len - keep;
        }
        if (audit) {
            audit->fragments_included++;
            char line[512];
            snprintf(line, sizeof(line), "  [%s] %s : %zu bytes%s\n",
                     np_track_name(f->track), f->source, keep,
                     truncated ? " (TRUNCATED)" : "");
            audit_append(audit->audit, sizeof(audit->audit), line);
        }
        if (keep) {
            if (used + keep + 2 > cap) {
                size_t nc = used + keep + 2;
                char *p = (char *)realloc(buf, nc);
                if (!p) { free(buf); return false; }
                buf = p; cap = nc;
            }
            memcpy(buf + used, f->text, keep);
            used += keep;
            buf[used++] = '\n';
            if (audit) audit->total_chars += keep;
        }
    }
    if (used < cap) buf[used] = '\0';
    *out_text = buf;
    *out_len = used;
    return true;
}

void np_ctx_free_text(char *text) { free(text); }
