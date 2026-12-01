/* np_f5ooxml.c — F2 → F5 证据回跳联调（只读、fail-closed）。
 *
 * 关键不变量：
 *   1. 结构路径必须先命中 np_ooxml 真实解析出的节点（不信任模型路径）；
 *   2. XML 部件只解包到内存缓冲，不写盘；
 *   3. XML 路径要求 F5 起点与 F2 part_offset 严格相等；sheet/table 路径
 *      用 workbook.xml 的 <sheet> 节点做 F2 锚点，再由 rels 找到工作表
 *      XML，定位真实 <c r="..."> 元素（跨部件，不做偏移相等）；
 *   4. Citation 绑定范围与本地回读 CRC32 后再输出，失败不动 out。
 */
#include "np_f5ooxml.h"
#include "np_integrity.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NP_F5OX_META_CAP (64u * 1024u)

#ifdef _WIN32
/* MSVC /W4 下 fopen 触发 C4996，统一走 fopen_s。 */
static FILE *fx_fopen(const char *path, const char *mode) {
    FILE *fp = NULL;
    if (fopen_s(&fp, path, mode) != 0) return NULL;
    return fp;
}
#else
static FILE *fx_fopen(const char *path, const char *mode) {
    return fopen(path, mode);
}
#endif

const char *np_f5ox_status_name(np_f5ox_status_t s) {
    switch (s) {
        case NP_F5OX_OK:          return "OK";
        case NP_F5OX_ERR_ARG:     return "参数无效";
        case NP_F5OX_ERR_OPEN:    return "无法读取文档";
        case NP_F5OX_ERR_TOO_BIG: return "文档或部件超限";
        case NP_F5OX_ERR_CRC:     return "文档已变更";
        case NP_F5OX_ERR_PARSE:   return "OOXML 解析失败";
        case NP_F5OX_ERR_NO_NODE: return "路径未命中结构节点";
        case NP_F5OX_ERR_NO_SHEET:return "工作表不存在";
        case NP_F5OX_ERR_NO_CELL: return "单元格不存在";
        case NP_F5OX_ERR_ANCHOR:  return "sheet 锚点与 F2 冲突";
        case NP_F5OX_ERR_NO_PART: return "部件不存在";
        case NP_F5OX_ERR_EXTRACT: return "部件解包失败";
        case NP_F5OX_ERR_LOCATE:  return "F5 定位失败";
        case NP_F5OX_ERR_DRIFT:   return "F2/F5 偏移漂移";
        case NP_F5OX_ERR_READBACK:return "本地回读失败";
        case NP_F5OX_ERR_CITE:    return "引用校验失败";
        default:                  return "?";
    }
}

static void fx_fail(np_f5ox_result_t *out, np_f5ox_status_t st) {
    if (out) out->status = st;
}

/* OPC 部件名在 F2 节点路径里带前导 '/'，输入语法允许省略；统一去掉后比较。 */
static bool fx_canonical(const np_f5_path_t *src, char *buf, size_t cap) {
    np_f5_path_t p = *src;
    const char *s = p.part;
    while (*s == '/') s++;
    snprintf(p.part, sizeof p.part, "%s", s);
    return np_f5_format(&p, buf, cap);
}

/* 把 F2 节点路径与输入路径都规范化后比较；节点路径本身即白名单。 */
static bool fx_node_matches(const np_ox_node_t *nd, const char *canon) {
    np_f5_path_t p;
    char buf[NP_F5_PATH_CAP];
    if (!nd || !canon || nd->type == NP_OX_NODE_PART) return false;
    if (!np_f5_parse(nd->path, &p)) return false;   /* 部件根节点无 # */
    if (!fx_canonical(&p, buf, sizeof buf)) return false;
    return strcmp(buf, canon) == 0;
}

/* p.part 的静态快照：core 内调用点需要稳定指针。 */
static const char *part_of(const np_f5_path_t *p) {
    const char *s = p->part;
    while (*s == '/') s++;
    return s;
}

static np_f5ox_status_t fx_extract_status(np_ox_status_t xs) {
    if (xs == NP_OX_OK) return NP_F5OX_OK;
    if (xs == NP_OX_ERR_TOO_BIG) return NP_F5OX_ERR_TOO_BIG;
    if (xs == NP_OX_ERR_NOT_OPC) return NP_F5OX_ERR_NO_PART;
    return NP_F5OX_ERR_EXTRACT;
}

static void fx_fill_line_col(const char *text, size_t start, np_f5_range_t *r) {
    size_t line = 1, last = 1;
    for (size_t i = 0; i < start; i++)
        if (text[i] == '\n') { line++; last = i + 1; }
    r->line = (unsigned)line;
    r->col = (unsigned)(start - last + 1u);
}

/* 轻量标签游标：跳过属性里引号包裹的 '>'，返回开/闭与自闭合标记。 */
static bool fx_next_tag(const char *s, size_t n, size_t *at,
                        size_t *ts, size_t *te, bool *closing, bool *self_close) {
    size_t i = *at;
    while (i < n && s[i] != '<') i++;
    if (i >= n) return false;
    size_t q = i + 1;
    bool close = false;
    if (q < n && s[q] == '/') { close = true; q++; }
    size_t e = q;
    char quote = 0;
    while (e < n) {
        char c = s[e];
        if (quote) { if (c == quote) quote = 0; }
        else if (c == '"' || c == '\'') quote = c;
        else if (c == '>') break;
        e++;
    }
    if (e >= n) return false;
    bool self = false;
    size_t k = e;
    while (k > q && isspace((unsigned char)s[k - 1])) k--;
    if (k > q && s[k - 1] == '/') self = true;
    *ts = i; *te = e + 1; *closing = close; *self_close = self; *at = e + 1;
    return true;
}

static bool fx_tag_is(const char *s, size_t ts, size_t te, const char *name) {
    size_t i = ts + 1, nl = strlen(name);
    if (i >= te) return false;
    if (s[i] == '/') i++;
    if (te - i < nl) return false;
    if (memcmp(s + i, name, nl) != 0) return false;
    size_t e = i + nl;
    return e == te || s[e] == ' ' || s[e] == '\t' || s[e] == '\r' ||
           s[e] == '\n' || s[e] == '/' || s[e] == '>';
}

/* 从标签文本里取属性值（支持 name / r:id / Id / r / Target）。 */
static bool fx_attr(const char *s, size_t ts, size_t te,
                    const char *name, char *out, size_t cap) {
    const char *tag = s + ts + 1;
    size_t n = te - ts - 1, nl = strlen(name);
    if (!cap) return false;
    out[0] = 0;
    for (size_t i = 0; i + nl <= n; i++) {
        if (memcmp(tag + i, name, nl) != 0) continue;
        bool before = (i == 0) || tag[i-1] == ' ' || tag[i-1] == '\t' ||
                      tag[i-1] == '\r' || tag[i-1] == '\n' || tag[i-1] == ':';
        bool after = (i + nl < n) && (tag[i+nl] == '=' ||
                     isspace((unsigned char)tag[i+nl]));
        if (!before || !after) continue;
        size_t k = i + nl;
        while (k < n && isspace((unsigned char)tag[k])) k++;
        if (k >= n || tag[k] != '=') continue;
        k++;
        while (k < n && isspace((unsigned char)tag[k])) k++;
        if (k >= n || (tag[k] != '"' && tag[k] != '\'')) continue;
        char q = tag[k++];
        size_t o = 0;
        while (k < n && tag[k] != q && o + 1 < cap) out[o++] = tag[k++];
        out[o] = 0;
        return o > 0;
    }
    return false;
}

/* ---- XML 结构路径（原 F2→F5 链） ------------------------------------- */
static bool fx_verify_xml_core(const unsigned char *zip, size_t zip_len,
                               const char *file_hint, const np_f5_path_t *p,
                               const char *canon, np_f5ox_result_t *out) {
    np_ox_doc_t *doc = NULL;
    char *text = NULL;
    bool ok = false;
    size_t text_len = 0;
    const char *part = NULL;
    int node = -1;

    doc = (np_ox_doc_t *)malloc(sizeof *doc);
    text = (char *)malloc((size_t)NP_OX_MAX_XML + 1u);
    if (!doc || !text) { fx_fail(out, NP_F5OX_ERR_TOO_BIG); goto done; }

    if (np_ox_parse_mem(zip, zip_len, doc) != NP_OX_OK || !doc->valid) {
        fx_fail(out, NP_F5OX_ERR_PARSE);
        goto done;
    }
    for (int i = 0; i < doc->nnodes; i++) {
        if (fx_node_matches(&doc->nodes[i], canon)) { node = i; break; }
    }
    if (node < 0) { fx_fail(out, NP_F5OX_ERR_NO_NODE); goto done; }

    part = part_of(p);
    if (!*part) { fx_fail(out, NP_F5OX_ERR_NO_PART); goto done; }
    {
        np_f5ox_status_t xs = fx_extract_status(np_ox_extract_part_mem(
            zip, zip_len, doc, part, (unsigned char *)text,
            (size_t)NP_OX_MAX_XML + 1u, &text_len));
        if (xs != NP_F5OX_OK) { fx_fail(out, xs); goto done; }
    }

    {
        np_f5_range_t r;
        np_citation_t cite;
        uint32_t h = 0;
        const np_ox_node_t *nd = &doc->nodes[node];
        if (!np_f5_locate(p, text, text_len, &r)) {
            fx_fail(out, NP_F5OX_ERR_LOCATE);
            goto done;
        }
        if (r.start != nd->part_offset) {
            fx_fail(out, NP_F5OX_ERR_DRIFT);
            goto done;
        }
        if (!np_f5_make_citation(file_hint ? file_hint : "memory.ooxml",
                                 canon, &cite)) {
            fx_fail(out, NP_F5OX_ERR_CITE);
            goto done;
        }
        cite.start = r.start;
        cite.end = r.end;
        {
            char ex[NP_F5_EXCERPT_CAP];
            if (!np_f5_verify(&cite, text, text_len, NULL, ex, sizeof ex, &h)) {
                fx_fail(out, NP_F5OX_ERR_CITE);
                goto done;
            }
            out->hash = h;
            memcpy(out->excerpt, ex, sizeof ex);
        }
        cite.excerpt_hash = h;

        out->status = NP_F5OX_OK;
        out->node_type = nd->type;
        out->f2_offset = nd->part_offset;
        out->anchor_offset = nd->part_offset;
        out->range = r;
        out->citation = cite;
        snprintf(out->part, sizeof out->part, "%s", part);
        snprintf(out->anchor_part, sizeof out->anchor_part, "%s", part);
        snprintf(out->path, sizeof out->path, "%s", canon);
        snprintf(out->label, sizeof out->label, "%s", nd->label);
        ok = true;
    }

done:
    free(text);
    free(doc);
    return ok;
}

/* ---- sheet!cell / table.col.row（工作簿 → rels → 工作表 XML） -------- */
static void fx_dir_of(const char *part, char *dir, size_t cap) {
    const char *slash = strrchr(part, '/');
    if (!slash) { if (cap) dir[0] = 0; return; }
    size_t n = (size_t)(slash - part);
    if (n >= cap) n = cap - 1;
    memcpy(dir, part, n);
    dir[n] = 0;
}

static bool fx_rels_path(const char *workbook, char *out, size_t cap) {
    char dir[NP_OX_MAX_PATH], base[NP_OX_MAX_PATH];
    fx_dir_of(workbook, dir, sizeof dir);
    const char *slash = strrchr(workbook, '/');
    snprintf(base, sizeof base, "%s", slash ? slash + 1 : workbook);
    if (dir[0])
        snprintf(out, cap, "%s/_rels/%s.rels", dir, base);
    else
        snprintf(out, cap, "_rels/%s.rels", base);
    return out[0] != 0;
}

/* 只接受包内相对路径：拒绝 '..'、反斜杠与空段，必要时补工作簿目录前缀。 */
static bool fx_rel_target(const char *target, const char *dir,
                          char *out, size_t cap) {
    if (!target || !*target || !cap) return false;
    if (strchr(target, '\\')) return false;
    const char *s = target;
    while (*s == '/') s++;
    while (s[0] == '.' && s[1] == '/') s += 2;
    if (!*s) return false;
    for (const char *q = s; *q; q++)
        if (q[0] == '.' && q[1] == '.' && (q[2] == '/' || q[2] == 0))
            return false;
    if (dir && *dir)
        snprintf(out, cap, "%s/%s", dir, s);
    else
        snprintf(out, cap, "%s", s);
    return out[0] != 0;
}

static bool fx_cell_ref(unsigned col, unsigned row, char *out, size_t cap) {
    char letters[8];
    int n = 0;
    if (!col || col > NP_F5_STEP_MAX) return false;
    while (col && n < (int)sizeof letters) {
        col--;
        letters[n++] = (char)('A' + col % 26u);
        col /= 26u;
    }
    if (!n || row == 0) return false;
    char rev[8];
    for (int i = 0; i < n; i++) rev[i] = letters[n - 1 - i];
    rev[n] = 0;
    snprintf(out, cap, "%s%u", rev, row);
    return out[0] != 0;
}

/* 在工作表 XML 里定位 <c r="REF" ...>...</c> 的原始字节区间。 */
static bool fx_locate_cell(const char *xml, size_t len, const char *ref,
                           np_f5_range_t *r) {
    size_t at = 0, ts = 0, te = 0;
    bool closing = false, self = false;
    while (fx_next_tag(xml, len, &at, &ts, &te, &closing, &self)) {
        if (closing || !fx_tag_is(xml, ts, te, "c")) continue;
        char got[32];
        if (!fx_attr(xml, ts, te, "r", got, sizeof got)) continue;
        if (strcmp(got, ref) != 0) continue;

        size_t end = self ? te : 0;
        if (!self) {
            size_t scan = te, ts2 = 0, te2 = 0;
            bool cl2 = false, sf2 = false;
            while (fx_next_tag(xml, len, &scan, &ts2, &te2, &cl2, &sf2)) {
                if (cl2 && fx_tag_is(xml, ts2, te2, "c")) { end = te2; break; }
            }
        }
        if (!end || end > len || end <= ts) return false;
        r->start = ts;
        r->end = end;
        fx_fill_line_col(xml, r->start, r);
        return true;
    }
    return false;
}

/* 解析 workbook.xml + rels，把 sheet 名/序号映射到真实工作表部件与 F2 锚点。 */
static np_f5ox_status_t fx_resolve_sheet(const unsigned char *zip, size_t zip_len,
        const np_ox_doc_t *doc, const np_f5_path_t *p,
        char *wb, size_t wb_cap, char *rels, size_t rels_cap,
        char *sheet_part, size_t part_cap, uint64_t *anchor_off) {
    if (!doc || doc->kind != NP_OX_EXCEL || !doc->main_part[0])
        return NP_F5OX_ERR_NO_SHEET;
    size_t wlen = 0, rlen = 0;
    np_f5ox_status_t xs = fx_extract_status(np_ox_extract_part_mem(
        zip, zip_len, doc, doc->main_part, (unsigned char *)wb, wb_cap, &wlen));
    if (xs != NP_F5OX_OK) return xs;

    int order = 0;
    int want_order = 0;
    bool found = false;
    size_t anchor = 0;
    char rid[NP_OX_MAX_PATH];
    rid[0] = 0;
    {
        size_t at = 0, ts = 0, te = 0;
        bool closing = false, self = false;
        while (fx_next_tag(wb, wlen, &at, &ts, &te, &closing, &self)) {
            if (closing || !fx_tag_is(wb, ts, te, "sheet")) continue;
            order++;
            char name[NP_F5_SHEET_CAP], id[NP_OX_MAX_PATH];
            bool want = false;
            if (fx_attr(wb, ts, te, "name", name, sizeof name)) {
                want = (p->kind == NP_F5_SHEET && strcmp(name, p->sheet) == 0);
            }
            if (p->kind == NP_F5_TABLE && p->table == (unsigned)order) want = true;
            if (fx_attr(wb, ts, te, "r:id", id, sizeof id)) {
                if (want) {
                    snprintf(rid, sizeof rid, "%s", id);
                    anchor = ts;
                    want_order = order;
                    found = true;
                }
            }
        }
    }
    if (!found || !rid[0]) return NP_F5OX_ERR_NO_SHEET;

    /* F2 的 sheet 节点必须与该序号的 <sheet> 标签同偏移。 */
    {
        int k = 0;
        bool matched = false;
        for (int i = 0; i < doc->nnodes; i++) {
            if (doc->nodes[i].type != NP_OX_NODE_SHEET) continue;
            k++;
            if (k == want_order) {
                matched = (doc->nodes[i].part_offset == anchor);
                break;
            }
        }
        if (!matched) return NP_F5OX_ERR_ANCHOR;
    }
    if (anchor_off) *anchor_off = (uint64_t)anchor;

    char relpart[NP_OX_MAX_PATH];
    if (!fx_rels_path(doc->main_part, relpart, sizeof relpart))
        return NP_F5OX_ERR_NO_PART;
    xs = fx_extract_status(np_ox_extract_part_mem(
        zip, zip_len, doc, relpart, (unsigned char *)rels, rels_cap, &rlen));
    if (xs != NP_F5OX_OK) return xs;

    char target[NP_OX_MAX_PATH];
    target[0] = 0;
    {
        size_t at = 0, ts = 0, te = 0;
        bool closing = false, self = false;
        while (fx_next_tag(rels, rlen, &at, &ts, &te, &closing, &self)) {
            if (closing || !fx_tag_is(rels, ts, te, "Relationship")) continue;
            char id[NP_OX_MAX_PATH];
            if (!fx_attr(rels, ts, te, "Id", id, sizeof id)) continue;
            if (strcmp(id, rid) != 0) continue;
            if (fx_attr(rels, ts, te, "Target", target, sizeof target)) break;
        }
    }
    if (!target[0]) return NP_F5OX_ERR_NO_PART;
    {
        char dir[NP_OX_MAX_PATH];
        fx_dir_of(doc->main_part, dir, sizeof dir);
        if (!fx_rel_target(target, dir, sheet_part, part_cap))
            return NP_F5OX_ERR_NO_PART;
    }
    return np_ox_find_part(doc, sheet_part) ? NP_F5OX_OK : NP_F5OX_ERR_NO_PART;
}

static bool fx_verify_sheet_core(const unsigned char *zip, size_t zip_len,
                                 const char *file_hint, const np_f5_path_t *p,
                                 const char *canon, np_f5ox_result_t *out) {
    np_ox_doc_t *doc = NULL;
    char *wb = NULL, *rels = NULL, *sheet = NULL;
    bool ok = false;
    size_t slen = 0;
    char part[NP_OX_MAX_PATH], ref[32], cell[NP_F5_SHEET_CAP];
    uint64_t anchor = 0;
    np_f5_range_t r;

    doc = (np_ox_doc_t *)malloc(sizeof *doc);
    wb = (char *)malloc(NP_F5OX_META_CAP);
    rels = (char *)malloc(NP_F5OX_META_CAP);
    sheet = (char *)malloc((size_t)NP_OX_MAX_XML + 1u);
    if (!doc || !wb || !rels || !sheet) {
        fx_fail(out, NP_F5OX_ERR_TOO_BIG);
        goto done;
    }
    if (np_ox_parse_mem(zip, zip_len, doc) != NP_OX_OK || !doc->valid) {
        fx_fail(out, NP_F5OX_ERR_PARSE);
        goto done;
    }
    {
        np_f5ox_status_t xs = fx_resolve_sheet(zip, zip_len, doc, p,
            wb, NP_F5OX_META_CAP, rels, NP_F5OX_META_CAP,
            part, sizeof part, &anchor);
        if (xs != NP_F5OX_OK) { fx_fail(out, xs); goto done; }
    }
    {
        np_f5ox_status_t xs = fx_extract_status(np_ox_extract_part_mem(
            zip, zip_len, doc, part, (unsigned char *)sheet,
            (size_t)NP_OX_MAX_XML + 1u, &slen));
        if (xs != NP_F5OX_OK) { fx_fail(out, xs); goto done; }
    }
    if (p->kind == NP_F5_SHEET) {
        snprintf(cell, sizeof cell, "%s", p->sheet);
        if (!fx_cell_ref(p->cell_col, p->cell_row, ref, sizeof ref)) {
            fx_fail(out, NP_F5OX_ERR_ARG);
            goto done;
        }
    } else {
        if (!fx_cell_ref(p->col, p->row, ref, sizeof ref)) {
            fx_fail(out, NP_F5OX_ERR_ARG);
            goto done;
        }
        snprintf(cell, sizeof cell, "#%u", p->table);
    }
    if (!fx_locate_cell(sheet, slen, ref, &r)) {
        fx_fail(out, NP_F5OX_ERR_NO_CELL);
        goto done;
    }

    {
        np_citation_t cite;
        size_t n = r.end - r.start;
        if (!n || n >= NP_F5_EXCERPT_CAP) {
            fx_fail(out, NP_F5OX_ERR_READBACK);
            goto done;
        }
        if (!np_f5_make_citation(file_hint ? file_hint : "memory.ooxml",
                                 canon, &cite)) {
            fx_fail(out, NP_F5OX_ERR_CITE);
            goto done;
        }
        /* 工作表 XML 不是 F5 的分隔符文本，不能走 np_f5_verify；
         * 这里直接对真实 XML 字节做同样的本地回读与 CRC32 绑定。 */
        out->hash = np_crc32((const unsigned char *)sheet + r.start, n);
        memcpy(out->excerpt, sheet + r.start, n);
        out->excerpt[n] = 0;
        cite.start = r.start;
        cite.end = r.end;
        cite.excerpt_hash = out->hash;

        out->status = NP_F5OX_OK;
        out->node_type = NP_OX_NODE_SHEET;
        out->f2_offset = anchor;
        out->anchor_offset = anchor;
        out->range = r;
        out->citation = cite;
        snprintf(out->part, sizeof out->part, "%s", part);
        snprintf(out->anchor_part, sizeof out->anchor_part, "%s",
                 doc->main_part);
        snprintf(out->path, sizeof out->path, "%s", canon);
        snprintf(out->label, sizeof out->label, "%s", ref);
        (void)cell;
        ok = true;
    }

done:
    free(sheet);
    free(rels);
    free(wb);
    free(doc);
    return ok;
}

/* ---- 公共入口 -------------------------------------------------------- */
static bool fx_verify_core(const unsigned char *zip, size_t zip_len,
                           const char *file_hint, const char *f5_path,
                           np_f5ox_result_t *out) {
    np_f5_path_t p;
    char canon[NP_F5_PATH_CAP];

    if (!out) return false;
    memset(out, 0, sizeof *out);
    out->status = NP_F5OX_ERR_ARG;
    if (!zip || !zip_len || !f5_path || !*f5_path) return false;
    if (!np_f5_parse(f5_path, &p)) return false;
    if (!fx_canonical(&p, canon, sizeof canon)) return false;

    if (p.kind == NP_F5_XML)
        return fx_verify_xml_core(zip, zip_len, file_hint, &p, canon, out);
    if (p.kind == NP_F5_SHEET || p.kind == NP_F5_TABLE)
        return fx_verify_sheet_core(zip, zip_len, file_hint, &p, canon, out);
    return false;
}

bool np_f5ox_verify_mem(const unsigned char *zip, size_t zip_len,
                        const char *f5_path, np_f5ox_result_t *out) {
    return fx_verify_core(zip, zip_len, NULL, f5_path, out);
}

bool np_f5ox_verify_file(const char *docx_path, const char *f5_path,
                         uint32_t expected_crc, np_f5ox_result_t *out) {
    if (!out) return false;
    memset(out, 0, sizeof *out);
    out->status = NP_F5OX_ERR_ARG;
    if (!docx_path || !*docx_path || !f5_path) return false;

    FILE *f = fx_fopen(docx_path, "rb");
    if (!f) { fx_fail(out, NP_F5OX_ERR_OPEN); return false; }
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); fx_fail(out, NP_F5OX_ERR_OPEN); return false; }
    long szl = ftell(f);
    if (szl < 0 || (uint64_t)szl > NP_OX_MAX_ZIP) {
        fclose(f); fx_fail(out, NP_F5OX_ERR_TOO_BIG); return false;
    }
    rewind(f);
    size_t n = (size_t)szl;
    unsigned char *buf = (unsigned char *)malloc(n ? n : 1);
    if (!buf) { fclose(f); fx_fail(out, NP_F5OX_ERR_TOO_BIG); return false; }
    if (n && fread(buf, 1, n, f) != n) {
        free(buf); fclose(f); fx_fail(out, NP_F5OX_ERR_OPEN); return false;
    }
    fclose(f);

    if (expected_crc && np_crc32(buf, n) != expected_crc) {
        free(buf); fx_fail(out, NP_F5OX_ERR_CRC); return false;
    }
    {
        const char *base = docx_path;
        const char *q;
        for (q = docx_path; *q; q++)
            if (*q == '/' || *q == '\\') base = q + 1;
        bool ok = fx_verify_core(buf, n, base, f5_path, out);
        free(buf);
        return ok;
    }
}
