/* np_f5path.c - F5 format path syntax + evidence read-back (see header). */
#include "np_f5path.h"
#include "np_integrity.h"

#include <stdio.h>
#include <string.h>
#include <ctype.h>

#define NP_F5_STACK_MAX 32

static bool first_tag_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static bool rest_tag_char(char c)
{
    return first_tag_char(c) || (c >= '0' && c <= '9') ||
           c == ':' || c == '-' || c == '.';
}

static bool parse_dec(const char *s, size_t n, unsigned max, unsigned *out)
{
    unsigned v = 0;
    size_t i;
    if (n == 0 || n > 10) return false;
    for (i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') return false;
        v = v * 10u + (unsigned)(s[i] - '0');
        if (v > max) return false;
    }
    if (v == 0) return false;                 /* all fields are 1-based */
    *out = v;
    return true;
}

static bool part_char_ok(char c)
{
    return isalnum((unsigned char)c) || c == '/' || c == '.' ||
           c == '-' || c == '_' || c == '\\' || c == '(' || c == ')';
}

/* ---------- XML path: /part#/tag[0]/tag[1]/... ---------- */
static bool parse_xml(const char *s, size_t len, np_f5_path_t *out)
{
    const char *hash = strchr(s, '#');
    (void)len;
    const char *p;
    size_t part_len;
    int step = 0;

    if (!hash || hash == s) return false;
    part_len = (size_t)(hash - s);
    if (part_len == 0 || part_len >= sizeof out->part) return false;
    for (p = s; p < hash; p++)
        if (!part_char_ok(*p)) return false;
    memcpy(out->part, s, part_len);
    out->part[part_len] = '\0';

    p = hash + 1;
    if (*p != '/') return false;              /* must start at document root */
    p++;
    while (*p) {
        const char *tag = p;
        size_t tn = 0;
        unsigned idx = 0;
        if (!first_tag_char(*p)) return false;
        while (rest_tag_char(*p)) { p++; tn++; }
        if (tn == 0 || tn >= sizeof out->tags[0]) return false;
        if (step >= NP_F5_NODES_MAX) return false;
        memcpy(out->tags[step], tag, tn);
        out->tags[step][tn] = '\0';

        if (*p == '[') {
            const char *d = ++p;
            while (*p && *p >= '0' && *p <= '9') p++;
            if (*p != ']') return false;
            if (!parse_dec(d, (size_t)(p - d), NP_F5_STEP_MAX, &idx)) {
                idx = 0;                       /* [0] is valid for siblings */
                if (p - d != 1 || d[0] != '0') return false;
            }
            p++;                               /* skip ']' */
        }
        out->idx[step] = (int)idx;
        step++;
        if (*p == '/') { p++; continue; }
        if (*p != '\0') return false;
    }
    if (step == 0) return false;
    out->ntags = step;
    out->kind = NP_F5_XML;
    return true;
}

static bool sheet_char_ok(char c)
{
    return isalnum((unsigned char)c) || c == '_' || c == ' ' ||
           c == '-' || c == '.' || c == '\'';
}

static bool parse_sheet(const char *s, size_t len, np_f5_path_t *out)
{
    size_t bang = 0, sn = 0, i;
    const char *cell;
    size_t cn = 0, letters = 0, digits = 0;
    unsigned col = 0, row = 0;
    bool quoted;

    while (bang < len && s[bang] != '!') bang++;
    if (bang == 0 || bang >= len) return false;
    quoted = (s[0] == '\'');
    if (quoted) {
        if (bang < 2 || s[bang - 1] != '\'') return false;
        sn = bang - 2;
        if (sn == 0 || sn >= sizeof out->sheet) return false;
        for (i = 0; i < sn; i++)
            if (!sheet_char_ok(s[1 + i])) return false;
        memcpy(out->sheet, s + 1, sn);
    } else {
        sn = bang;
        if (sn == 0 || sn >= sizeof out->sheet) return false;
        for (i = 0; i < sn; i++)
            if (!sheet_char_ok(s[i]) || s[i] == ' ') return false;
        memcpy(out->sheet, s, sn);
    }
    out->sheet[sn] = '\0';

    cell = s + bang + 1;
    cn = len - bang - 1;
    while (letters < cn && cell[letters] >= 'A' && cell[letters] <= 'Z')
        letters++;
    if (letters == 0 || letters > 3) return false;
    digits = cn - letters;
    if (digits == 0 || digits > 7) return false;
    for (i = 0; i < letters; i++) {
        col = col * 26u + (unsigned)(cell[i] - 'A') + 1u;
        if (col > 16384u) return false;
    }
    if (!parse_dec(cell + letters, digits, 1048576u, &row)) return false;
    out->cell_col = col;
    out->cell_row = row;
    out->kind = NP_F5_SHEET;
    return true;
}

static bool parse_table(const char *s, size_t len, np_f5_path_t *out)
{
    unsigned v[3];
    size_t i, n = 0, start = 0;
    bool labelled = false;

    for (i = 0; i < len; i++)
        if (s[i] == '.') n++;
    if (n == 2) {
        for (i = 0; i < 3; i++) {
            size_t ds = start;
            while (start < len && s[start] != '.') start++;
            if (!parse_dec(s + ds, start - ds, NP_F5_STEP_MAX, &v[i]))
                return false;
            if (start < len) start++;
        }
    } else {
        /* db.table.T.col.C.row.R - case-insensitive labels from F4. */
        static const char *keys[] = { "db.table.", ".col.", ".row." };
        size_t pos = 0;
        for (i = 0; i < 3; i++) {
            size_t kl = strlen(keys[i]);
            if (len < pos + kl) return false;
            for (n = 0; n < kl; n++)
                if (tolower((unsigned char)s[pos + n]) != keys[i][n])
                    return false;
            pos += kl;
            start = pos;
            while (pos < len && s[pos] >= '0' && s[pos] <= '9') pos++;
            if (!parse_dec(s + start, pos - start, NP_F5_STEP_MAX, &v[i]))
                return false;
        }
        labelled = pos == len;
        if (!labelled) return false;
    }
    out->table = v[0];
    out->col = v[1];
    out->row = v[2];
    out->kind = NP_F5_TABLE;
    return true;
}

bool np_f5_parse(const char *s, np_f5_path_t *out)
{
    size_t len;
    np_f5_path_t tmp;

    if (!s || !out || !*s) return false;
    len = strlen(s);
    if (len == 0 || len >= NP_F5_PATH_CAP) return false;
    memset(&tmp, 0, sizeof tmp);
    if (strchr(s, '#')) {
        if (!parse_xml(s, len, &tmp)) return false;
    } else if (strchr(s, '!')) {
        if (!parse_sheet(s, len, &tmp)) return false;
    } else {
        if (!parse_table(s, len, &tmp)) return false;
    }
    *out = tmp;
    return true;
}

static bool append_str(char *buf, size_t cap, size_t *used, const char *s)
{
    size_t n = strlen(s);
    int w;
    if (*used >= cap) return false;
    w = snprintf(buf + *used, cap - *used, "%s", s);
    if (w < 0 || (size_t)w != n || *used + n >= cap) return false;
    *used += n;
    return true;
}

static void col_letters(unsigned col, char *buf, size_t cap)
{
    char rev[8];
    int n = 0, i = 0;
    while (col > 0 && n < 7) {
        unsigned r = (col - 1u) % 26u;
        rev[n++] = (char)('A' + r);
        col = (col - 1u) / 26u;
    }
    while (n > 0 && (size_t)i + 1 < cap) buf[i++] = rev[--n];
    buf[i] = '\0';
}

bool np_f5_format(const np_f5_path_t *p, char *buf, size_t cap)
{
    size_t used = 0;
    char num[32];
    char letters[8];

    if (!p || !buf || cap == 0) return false;
    buf[0] = '\0';
    if (p->kind == NP_F5_XML) {
        int i;
        if (p->ntags <= 0 || p->ntags > NP_F5_NODES_MAX) return false;
        if (!append_str(buf, cap, &used, p->part)) return false;
        if (!append_str(buf, cap, &used, "#")) return false;
        for (i = 0; i < p->ntags; i++) {
            int w = snprintf(num, sizeof num, "[%d]", p->idx[i]);
            if (w < 0 || (size_t)w >= sizeof num) return false;
            if (!append_str(buf, cap, &used, "/")) return false;
            if (!append_str(buf, cap, &used, p->tags[i])) return false;
            if (!append_str(buf, cap, &used, num)) return false;
        }
        return true;
    }
    if (p->kind == NP_F5_SHEET) {
        bool quote = strchr(p->sheet, ' ') != NULL;
        if (!p->sheet[0] || !p->cell_col || !p->cell_row) return false;
        if (quote && !append_str(buf, cap, &used, "'")) return false;
        if (!append_str(buf, cap, &used, p->sheet)) return false;
        if (quote && !append_str(buf, cap, &used, "'")) return false;
        if (!append_str(buf, cap, &used, "!")) return false;
        col_letters(p->cell_col, letters, sizeof letters);
        if (!append_str(buf, cap, &used, letters)) return false;
        if (snprintf(num, sizeof num, "%u", p->cell_row) < 0) return false;
        return append_str(buf, cap, &used, num);
    }
    if (p->kind == NP_F5_TABLE) {
        int w;
        if (!p->table || !p->col || !p->row) return false;
        w = snprintf(num, sizeof num, "%u.%u.%u", p->table, p->col, p->row);
        if (w < 0 || (size_t)w >= sizeof num) return false;
        return append_str(buf, cap, &used, num);
    }
    return false;
}

bool np_f5_make_citation(const char *file, const char *syntax,
                         np_citation_t *out)
{
    np_f5_path_t p;
    np_citation_t tmp;
    char canon[NP_F5_PATH_CAP];
    size_t n;

    if (!file || !*file || !syntax || !out) return false;
    if (!np_f5_parse(syntax, &p)) return false;
    if (!np_f5_format(&p, canon, sizeof canon)) return false;
    n = strlen(file);
    if (n == 0 || n >= sizeof tmp.file) return false;
    memset(&tmp, 0, sizeof tmp);
    memcpy(tmp.file, file, n + 1);
    memcpy(tmp.path, canon, strlen(canon) + 1);
    tmp.kind = NP_CITE_STRUCT;
    *out = tmp;
    return true;
}

/* ---------- XML scan: strict parent/child steps, sibling indices ---------- */
static bool skip_to(const char *text, size_t len, size_t *at,
                    const char *mark, size_t mlen)
{
    size_t i = *at + mlen;
    while (i + mlen <= len) {
        if (memcmp(text + i, mark, mlen) == 0) { *at = i + mlen; return true; }
        i++;
    }
    return false;
}

static bool locate_xml(const np_f5_path_t *p, const char *text, size_t len,
                       np_f5_range_t *out)
{
    bool active[NP_F5_STACK_MAX];
    unsigned seen[NP_F5_STACK_MAX];
    size_t starts[NP_F5_STACK_MAX];
    bool has_start[NP_F5_STACK_MAX];
    int depth = 0;
    size_t i = 0;

    memset(active, 0, sizeof active);
    memset(seen, 0, sizeof seen);
    memset(has_start, 0, sizeof has_start);
    while (i < len) {
        size_t tag_start, tag_end, q;
        bool self_close;
        if (text[i] != '<') { i++; continue; }
        tag_start = i;
        if (i + 4 <= len && memcmp(text + i, "<!--", 4) == 0) {
            if (!skip_to(text, len, &i, "-->", 3)) return false;
            continue;
        }
        if (i + 9 <= len && memcmp(text + i, "<![CDATA[", 9) == 0) {
            if (!skip_to(text, len, &i, "]]>", 3)) return false;
            continue;
        }
        if (i + 2 <= len && text[i + 1] == '?') {
            if (!skip_to(text, len, &i, "?>", 2)) return false;
            continue;
        }
        if (i + 2 <= len && text[i + 1] == '!') {
            if (!skip_to(text, len, &i, ">", 1)) return false;
            continue;
        }
        {
            bool closing = (i + 1 < len && text[i + 1] == '/');
            while (i < len && text[i] != '>') i++;
            if (i >= len) return false;       /* truncated tag */
            tag_end = i + 1;
            if (closing) {
                /* closing tag; the matched element is the top of the stack */
                size_t close_end = tag_end;
            if (depth <= 0) return false;
            depth--;
            if (depth == p->ntags - 1 && active[depth] && has_start[depth]) {
                out->start = starts[depth];
                out->end = close_end;
                return true;
            }
            i = close_end;
            continue;
            }
        }
        q = tag_start + 1;
        while (q < tag_end && text[q] == '/') q++;
        {
            size_t tn = 0;
            char tag[NP_F5_TAG_CAP];
            while (q < tag_end && rest_tag_char(text[q]) && tn + 1 < sizeof tag)
                tag[tn++] = text[q++];
            tag[tn] = '\0';
            if (tn == 0) return false;
            self_close = false;
            {
                size_t k = tag_end - 1;
                while (k > q && isspace((unsigned char)text[k - 1])) k--;
                if (k > q && text[k - 1] == '/') self_close = true;
            }
            if (depth < NP_F5_STACK_MAX) {
                bool hit = false;
                if (depth < p->ntags && (depth == 0 || active[depth - 1]) &&
                    strcmp(tag, p->tags[depth]) == 0) {
                    unsigned ord = seen[depth]++;
                    hit = (ord == (unsigned)p->idx[depth]);
                }
                active[depth] = hit;
                has_start[depth] = hit;
                if (hit) starts[depth] = tag_start;
            }
            if (!self_close) {
                if (depth >= NP_F5_STACK_MAX) return false;
                depth++;
                seen[depth] = 0;
                active[depth] = false;
                has_start[depth] = false;
            } else if (depth == p->ntags - 1 && active[depth] &&
                       has_start[depth]) {
                out->start = starts[depth];
                out->end = tag_end;
                return true;
            }
        }
        i = tag_end;
    }
    return false;                             /* path not found -> drop */
}

/* ---------- row/column source text: sheet!cell and table.col.row ---------- */
static bool line_bounds(const char *text, size_t len, unsigned want,
                        size_t *ls, size_t *le)
{
    size_t i = 0, cur = 1;
    while (i < len && cur < want) {
        while (i < len && text[i] != '\n') i++;
        if (i >= len) return false;
        i++;
        cur++;
    }
    if (cur != want) return false;
    *ls = i;
    while (i < len && text[i] != '\n') i++;
    *le = i;
    if (*le > *ls && text[*le - 1] == '\r') (*le)--;
    return true;
}

static bool cell_bounds(const char *text, size_t len, unsigned row,
                        unsigned col, np_f5_range_t *out)
{
    size_t ls = 0, le = 0, i, cs;
    char delim = 0;

    if (!line_bounds(text, len, row, &ls, &le)) return false;
    for (i = ls; i < le; i++) {
        if (text[i] == ',' || text[i] == '\t') { delim = text[i]; break; }
    }
    cs = ls;
    if (delim) {
        unsigned c = 1;
        while (c < col) {
            while (cs < le && text[cs] != delim) cs++;
            if (cs >= le) return false;
            cs++;
            c++;
        }
        i = cs;
        while (i < le && text[i] != delim) i++;
    } else {
        if (col != 1) return false;
        i = le;
    }
    out->start = cs;
    out->end = i;
    return true;
}

static bool locate_sheet(const np_f5_path_t *p, const char *text, size_t len,
                         np_f5_range_t *out)
{
    np_f5_range_t tmp;
    if (!cell_bounds(text, len, p->cell_row, p->cell_col, &tmp)) return false;
    *out = tmp;
    return true;
}

static bool locate_table(const np_f5_path_t *p, const char *text, size_t len,
                         np_f5_range_t *out)
{
    size_t i = 0, ls = 0, le = 0, block_start = 0;
    unsigned table = 1, blank_lines = 0;

    while (i < len) {
        size_t s = i;
        bool empty;
        while (i < len && text[i] != '\n') i++;
        le = i;
        if (le > s && text[le - 1] == '\r') le--;
        empty = (le == s);
        if (empty) blank_lines++;
        if (blank_lines >= 1 && !empty) {
            /* a new block begins after one or more blank lines */
            block_start = s;
            blank_lines = 0;
            table++;
        }
        if (table == p->table && !empty) {
            np_f5_range_t tmp;
            unsigned local_row = p->row;
            /* count remaining lines of this block from block_start */
            size_t at = block_start;
            unsigned idx = 1;
            while (idx < local_row) {
                while (at < len && text[at] != '\n') at++;
                if (at >= len) return false;
                at++;
                if (at < len && text[at] == '\n') return false;
                idx++;
            }
            {
                size_t rs = at, re = at;
                char delim = 0;
                size_t k;
                while (re < len && text[re] != '\n') re++;
                if (re > rs && text[re - 1] == '\r') re--;
                for (k = rs; k < re; k++)
                    if (text[k] == ',' || text[k] == '\t') {
                        delim = text[k];
                        break;
                    }
                if (delim) {
                    unsigned c = 1;
                    while (c < p->col) {
                        while (rs < re && text[rs] != delim) rs++;
                        if (rs >= re) return false;
                        rs++;
                        c++;
                    }
                    k = rs;
                    while (k < re && text[k] != delim) k++;
                    tmp.start = rs;
                    tmp.end = k;
                } else {
                    if (p->col != 1) return false;
                    tmp.start = rs;
                    tmp.end = re;
                }
            }
            (void)ls;
            *out = tmp;
            return true;
        }
        ls = s;
        if (i < len) i++;
    }
    return false;
}

static void fill_line_col(const char *text, size_t start, np_f5_range_t *out)
{
    unsigned line = 1;
    size_t i, last = 0;
    for (i = 0; i < start; i++)
        if (text[i] == '\n') { line++; last = i + 1; }
    out->line = line;
    out->col = (unsigned)(start - last) + 1u;
}

bool np_f5_locate(const np_f5_path_t *p, const char *text, size_t len,
                  np_f5_range_t *out)
{
    np_f5_range_t r;
    if (!p || !text || !out || len == 0) return false;
    memset(&r, 0, sizeof r);
    if (p->kind == NP_F5_XML) {
        if (!locate_xml(p, text, len, &r)) return false;
    } else if (p->kind == NP_F5_SHEET) {
        if (!locate_sheet(p, text, len, &r)) return false;
    } else if (p->kind == NP_F5_TABLE) {
        if (!locate_table(p, text, len, &r)) return false;
    } else return false;
    if (r.end < r.start || r.end > len || r.start == r.end) return false;
    fill_line_col(text, r.start, &r);
    *out = r;
    return true;
}

bool np_f5_readback(const char *text, size_t len, const np_f5_range_t *r,
                    char *excerpt, size_t cap, uint32_t *out_hash)
{
    size_t n;
    uint32_t h;
    if (!text || !r || !excerpt || cap < 2) return false;
    if (r->start >= r->end || r->end > len) return false;
    n = r->end - r->start;
    if (n >= cap) return false;               /* never truncate an excerpt */
    memcpy(excerpt, text + r->start, n);
    excerpt[n] = '\0';
    h = np_crc32((const unsigned char *)excerpt, n);
    if (out_hash) *out_hash = h;
    return true;
}

bool np_f5_verify(const np_citation_t *c, const char *text, size_t len,
                  np_f5_range_t *out_range, char *excerpt, size_t cap,
                  uint32_t *out_hash)
{
    np_f5_path_t p;
    np_f5_range_t r;
    uint32_t h;
    if (!c || c->kind != NP_CITE_STRUCT || !text || !excerpt) return false;
    if (!np_f5_parse(c->path, &p)) return false;
    if (!np_f5_locate(&p, text, len, &r)) return false;
    if (c->start || c->end)
        if (c->start != r.start || c->end != r.end) return false;
    /* Hash the local source range first: no output is touched until every
     * gate passes (a rejected citation must not leak a partial excerpt). */
    h = np_crc32((const unsigned char *)text + r.start, r.end - r.start);
    if (c->excerpt_hash && c->excerpt_hash != h) return false;
    if (r.end - r.start >= cap) return false;
    memcpy(excerpt, text + r.start, r.end - r.start);
    excerpt[r.end - r.start] = '\0';
    if (out_range) *out_range = r;
    if (out_hash) *out_hash = h;
    return true;
}

const char *np_f5_kind_name(np_f5_kind_t kind)
{
    if (kind == NP_F5_XML) return "XML";
    if (kind == NP_F5_SHEET) return "SHEET";
    if (kind == NP_F5_TABLE) return "TABLE";
    return "?";
}
