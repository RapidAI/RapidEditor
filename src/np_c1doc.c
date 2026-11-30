/* np_c1doc.c — C1: 文档专属智能（实现）. 见 np_c1doc.h. */
#include "np_c1doc.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 大小写无关前 n 字节比较（strncasecmp 的可移植替身）。 */
static int nicmp(const char *a, const char *b, size_t n)
{
    size_t i;
    for (i = 0; i < n; ++i) {
        int ca = tolower((unsigned char)a[i]);
        int cb = tolower((unsigned char)b[i]);
        if (ca != cb) return ca - cb;
        if (ca == '\0') return 0;
    }
    return 0;
}

/* ------------------------------------------------------------ 工具 -- */
static void scpy(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    snprintf(dst, cap, "%s", src);
}

/* 左右去空白（原地截断式：返回修剪后首指针并把尾部置 NUL——src 必须可写）。 */
static char *trim_inplace(char *s)
{
    char *end;
    while (*s == ' ' || *s == '\t' || *s == '\r') ++s;
    end = s + strlen(s);
    while (end > s && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r'))
        *(--end) = '\0';
    return s;
}

/* ------------------------------------------------------ 状态名 -- */
const char *np_c1_status_name(np_c1_status_t s)
{
    switch (s) {
    case NP_C1_OK:         return "ok";
    case NP_C1_ERR_ARG:    return "bad-arg";
    case NP_C1_ERR_EMPTY:  return "empty";
    case NP_C1_ERR_PARSE:  return "parse";
    case NP_C1_ERR_NOFIX:  return "no-fix";
    }
    return "?";
}

const char *np_c1_severity_name(np_c1_severity_t s)
{
    switch (s) {
    case NP_C1_SEV_ERROR:   return "error";
    case NP_C1_SEV_WARNING: return "warning";
    case NP_C1_SEV_INFO:    return "info";
    case NP_C1_SEV_HINT:    return "hint";
    }
    return "?";
}

const char *np_c1_el_kind_name(np_c1_el_kind_t k)
{
    switch (k) {
    case NP_C1_EL_HEADING: return "heading";
    case NP_C1_EL_IMAGE:   return "image";
    case NP_C1_EL_LINK:    return "link";
    case NP_C1_EL_SECTION: return "section";
    }
    return "?";
}

/* ------------------------------------------------------ 通用诊断 -- */
static void diag_push(np_c1_diaglist_t *dl, np_c1_severity_t sev,
                      int line, const char *code, const char *fmt, ...)
{
    va_list ap;
    np_c1_diag_t *d;
    if (!dl || dl->n >= NP_C1_MAX_DIAGS) { if (dl) dl->truncated = true; return; }
    d = &dl->items[dl->n++];
    memset(d, 0, sizeof *d);
    d->severity = sev;
    d->line = line;
    scpy(d->code, sizeof d->code, code);
    va_start(ap, fmt);
    vsnprintf(d->message, sizeof d->message, fmt, ap);
    va_end(ap);
    if (sev == NP_C1_SEV_ERROR) ++dl->n_error;
    else if (sev == NP_C1_SEV_WARNING) ++dl->n_warning;
}

static void diaglist_reset(np_c1_diaglist_t *dl, const char *source)
{
    memset(dl, 0, sizeof *dl);
    dl->candidate = true;
    scpy(dl->source, sizeof dl->source, source);
}

int np_c1_render_diags(const np_c1_diaglist_t *dl, char *out, size_t cap)
{
    int i, used = 0;
    if (!dl || !out || cap == 0) return NP_C1_ERR_ARG;
    out[0] = '\0';
    used += snprintf(out + used, (used < 0 || (size_t)used >= cap) ? 0 : cap - (size_t)used,
                     "诊断 %d 条（error %d / warning %d）· 静态校验·候选·待确认\n",
                     dl->n, dl->n_error, dl->n_warning);
    for (i = 0; i < dl->n; ++i) {
        const np_c1_diag_t *d = &dl->items[i];
        if ((size_t)used >= cap - 1) break;   /* 容量不足：静默截断渲染 */
        used += snprintf(out + used, cap - (size_t)used,
                         "[%s] %s%s%s:%d %s\n",
                         np_c1_severity_name(d->severity),
                         d->code[0] ? d->code : "", d->code[0] ? " " : "",
                         d->line > 0 ? "line" : "",
                         d->line, d->message);
    }
    return used;
}

/* ------------------------------------------------------ Markdown 大纲 -- */
static bool is_atx_heading(const char *ls, int llen, int *level, int *body_off)
{
    int h = 0;
    while (h < llen && h < 6 && ls[h] == '#') ++h;
    if (h == 0 || h > 6) return false;
    if (h >= llen || (ls[h] != ' ' && ls[h] != '\t')) return false;
    *level = h;
    *body_off = h + 1;
    return true;
}

/* 全文扫描：需要字节偏移，按行自行遍历并跟踪 ``` 围栏状态。 */
np_c1_status_t np_c1_md_outline(const char *text, size_t len, np_c1_outline_t *out)
{
    size_t p = 0;
    int line_no = 1;
    bool in_fence = false;
    if (!out) return NP_C1_ERR_ARG;
    memset(out, 0, sizeof *out);
    out->candidate = true;
    scpy(out->source, sizeof out->source, "md-outline");
    if (!text) return NP_C1_ERR_ARG;
    if (len == 0) return NP_C1_ERR_EMPTY;
    while (p < len) {
        const char *ls = text + p;
        size_t e = p;
        int llen, level, body_off;
        while (e < len && text[e] != '\n') ++e;
        llen = (int)(e - p);
        if (llen > 0 && ls[llen - 1] == '\r') --llen;
        {
            int ind = 0;
            while (ind < llen && ind < 3 && ls[ind] == ' ') ++ind;
            if (llen - ind >= 3 && ls[ind] == '`' && ls[ind + 1] == '`' &&
                ls[ind + 2] == '`')
                in_fence = !in_fence;
        }
        if (!in_fence && is_atx_heading(ls, llen, &level, &body_off)) {
            if (out->n >= NP_C1_MAX_ITEMS) {
                out->truncated = true;
            } else {
                np_c1_outline_item_t *it = &out->items[out->n];
                char buf[NP_C1_MAX_TITLE];
                char *t;
                int tl = llen - body_off, n2;
                if (tl < 0) tl = 0;
                if (tl >= (int)sizeof buf) tl = (int)sizeof buf - 1;
                memcpy(buf, ls + body_off, (size_t)tl);
                buf[tl] = '\0';
                t = trim_inplace(buf);
                n2 = (int)strlen(t);
                while (n2 > 0 && t[n2 - 1] == '#') t[--n2] = '\0';
                while (n2 > 0 && (t[n2 - 1] == ' ' || t[n2 - 1] == '\t')) t[--n2] = '\0';
                memset(it, 0, sizeof *it);
                it->level = level;
                scpy(it->title, sizeof it->title, t);
                it->line = line_no;
                it->offset = (int)p;
                it->len = llen;
                ++out->n;
            }
        } else if (in_fence && is_atx_heading(ls, llen, &level, &body_off)) {
            ++out->n_skipped_fence;   /* 围栏内疑似标题（作者常见坑） */
        }
        ++line_no;
        p = e + 1;
    }
    if (out->n == 0 && out->n_skipped_fence == 0) return NP_C1_ERR_EMPTY;
    if (out->n == 0) return NP_C1_ERR_EMPTY;
    return NP_C1_OK;
}

int np_c1_outline_context(const np_c1_outline_t *o, const char *instruction,
                          char *out, size_t cap)
{
    int i, used = 0;
    if (!o || !out || cap == 0) return NP_C1_ERR_ARG;
    if (o->n == 0) return NP_C1_ERR_EMPTY;
    used += snprintf(out + used, cap - (size_t)used,
                     "以下是当前 Markdown 文档的大纲（按出现顺序）。请按用户意图"
                     "提出标题改写建议。\n\n--- 大纲 ---\n");
    for (i = 0; i < o->n; ++i) {
        if ((size_t)used >= cap - 1) break;
        used += snprintf(out + used, cap - (size_t)used,
                         "%d| H%d | 行 %d | %s\n",
                         i, o->items[i].level, o->items[i].line, o->items[i].title);
    }
    if (instruction && instruction[0])
        used += snprintf(out + used, cap - (size_t)used,
                         "\n--- 用户意图 ---\n%s\n", instruction);
    used += snprintf(out + used, cap - (size_t)used,
                     "\n--- 输出格式 ---\n"
                     "每行一个建议，格式：index|new_level|new_title|reason|conf\n"
                     "其中 index 为上方大纲序号，new_level 为 1..6，conf 为 0..1。\n"
                     "只输出建议行，不要解释，不要 Markdown 代码块。\n");
    return used;
}

np_c1_status_t np_c1_outline_apply_ai(const np_c1_outline_t *o,
                                      const char *ai_text, np_c1_rwset_t *out)
{
    const char *p;
    if (!o || !ai_text || !out) return NP_C1_ERR_ARG;
    memset(out, 0, sizeof *out);
    scpy(out->source, sizeof out->source, "ai");
    p = ai_text;
    while (*p) {
        const char *e = strchr(p, '\n');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        char line[NP_C1_MAX_TITLE + 128];
        char *fields[5];
        int nf = 0, idx = -1, lvl = 0, i;
        double conf = 0.0;
        char *q;
        if (n >= sizeof line) n = sizeof line - 1;
        memcpy(line, p, n);
        line[n] = '\0';
        p = e ? e + 1 : p + n;
        q = trim_inplace(line);
        if (!*q) continue;
        /* 按 '|' 切最多 5 段。 */
        fields[nf++] = q;
        for (i = 0; *q && nf < 5; ++i) {
            if (*q == '|') { *q = '\0'; fields[nf++] = q + 1; }
            ++q;
        }
        if (nf < 3) { ++out->n_rejected; continue; }
        idx = atoi(fields[0]);
        lvl = atoi(fields[1]);
        if (idx < 0 || idx >= o->n) { ++out->n_rejected; continue; }
        if (lvl < 1 || lvl > 6) { ++out->n_rejected; continue; }
        if (out->n >= NP_C1_MAX_ITEMS) { out->truncated = true; continue; }
        {
            np_c1_rw_t *rw = &out->items[out->n++];
            memset(rw, 0, sizeof *rw);
            rw->index = idx;
            rw->new_level = lvl;
            scpy(rw->new_title, sizeof rw->new_title, trim_inplace(fields[2]));
            if (nf >= 4) scpy(rw->reason, sizeof rw->reason, trim_inplace(fields[3]));
            if (nf >= 5) conf = strtod(fields[4], NULL);
            if (conf < 0.0) conf = 0.0;
            if (conf > 1.0) conf = 1.0;
            rw->conf = conf;
            rw->candidate = true;
        }
    }
    out->ai_used = true;
    if (out->n == 0) return NP_C1_ERR_NOFIX;
    return NP_C1_OK;
}

/* -------------------------------------------------------- Mermaid 校验 -- */
/* 大小写无关前缀匹配（对齐 CUI mm_istart 的语义：不含空白差异容忍）。 */
static bool istart(const char *s, int n, const char *kw)
{
    int i;
    for (i = 0; kw[i]; ++i) {
        if (i >= n) return false;
        if (tolower((unsigned char)s[i]) != tolower((unsigned char)kw[i]))
            return false;
    }
    return true;
}

static const char *skip_ws(const char *s, const char *end)
{
    while (s < end && (*s == ' ' || *s == '\t')) ++s;
    return s;
}

np_c1_status_t np_c1_mm_scan(const char *text, size_t len, np_c1_mmlist_t *out)
{
    size_t p = 0;
    int line_no = 1;
    if (!out) return NP_C1_ERR_ARG;
    memset(out, 0, sizeof *out);
    out->candidate = true;
    if (!text) return NP_C1_ERR_ARG;
    if (len == 0) return NP_C1_ERR_EMPTY;
    while (p < len) {
        const char *ls = text + p;
        size_t e = p;
        int llen, ind = 0;
        while (e < len && text[e] != '\n') ++e;
        llen = (int)(e - p);
        if (llen > 0 && ls[llen - 1] == '\r') --llen;
        while (ind < llen && ind < 3 && ls[ind] == ' ') ++ind;
        if (llen - ind >= 3 && ls[ind] == '`' && ls[ind + 1] == '`' &&
            ls[ind + 2] == '`') {
            bool closing = out->n > 0 && out->blocks[out->n - 1].end_line == 0;
            if (closing) {
                out->blocks[out->n - 1].end_line = line_no;
            } else if (istart(ls + ind + 3, llen - ind - 3, "mermaid")) {
                if (out->n >= NP_C1_MAX_BLOCKS) {
                    out->truncated = true;
                } else {
                    np_c1_mm_block_t *b = &out->blocks[out->n];
                    memset(b, 0, sizeof *b);
                    b->start_line = line_no;
                    b->offset = 0; /* 下面赋内容时再定 */
                    ++out->n;
                }
            }
        } else if (out->n > 0 && out->blocks[out->n - 1].end_line == 0) {
            np_c1_mm_block_t *b = &out->blocks[out->n - 1];
            int avail = (int)sizeof b->text - 1;
            int add = llen;
            if (b->content_len == 0) b->offset = (int)p;
            if (b->content_len < avail) {
                if (add > avail - b->content_len) add = avail - b->content_len;
                memcpy(b->text + b->content_len, ls, (size_t)add);
                b->content_len += add;
                b->text[b->content_len] = '\0';
                if (b->content_len < avail) {
                    b->text[b->content_len++] = '\n';
                    b->text[b->content_len] = '\0';
                }
            } else {
                b->text[avail] = '\0'; /* 容量满 */
            }
        }
        ++line_no;
        p = e + 1;
    }
    if (out->n == 0) return NP_C1_ERR_EMPTY;
    return NP_C1_OK;
}

np_c1_status_t np_c1_mm_validate(const np_c1_mmlist_t *ml, np_c1_diaglist_t *out)
{
    int bi;
    if (!ml || !out) return NP_C1_ERR_ARG;
    diaglist_reset(out, "mermaid-static");
    if (ml->n == 0) return NP_C1_ERR_EMPTY;
    for (bi = 0; bi < ml->n; ++bi) {
        const np_c1_mm_block_t *b = &ml->blocks[bi];
        char buf[NP_C1_MAX_BLOCK];
        char *save, *ln;
        int n_content = 0;
        bool header_ok = false;
        if (b->content_len == 0) {
            diag_push(out, NP_C1_SEV_ERROR, b->start_line + 1, "MM-EMPTY",
                      "块 B%d 为空图，预览将回退为代码块", bi);
            continue;
        }
        scpy(buf, sizeof buf, b->text);
        save = buf;
        while ((ln = strchr(save, '\n')) != NULL || *save) {
            char *line = ln ? ln : save + strlen(save);
            char *q;
            if (ln) *ln = '\0';
            q = trim_inplace(save);
            ++n_content;
            if (!*q || (q[0] == '%' && q[1] == '%')) { /* 空行/注释 */ }
            else if (!header_ok) {
                if (istart(q, (int)strlen(q), "graph") ||
                    istart(q, (int)strlen(q), "flowchart")) {
                    header_ok = true;
                    /* 方向 token 检查 */
                    {
                        const char *w = q;
                        while (w < line && *w && *w != ' ' && *w != '\t') ++w;
                        w = skip_ws(w, line);
                        if (w < line && *w) {
                            char dir[8]; int dn = 0;
                            while (w < line && *w && *w != ' ' && dn < 7) dir[dn++] = *w++;
                            dir[dn] = '\0';
                            if (dn > 0 && !(istart(dir, dn, "TD") && dn == 2) &&
                                !(istart(dir, dn, "TB") && dn == 2) &&
                                !(istart(dir, dn, "LR") && dn == 2) &&
                                !(istart(dir, dn, "BT") && dn == 2) &&
                                !(istart(dir, dn, "RL") && dn == 2))
                                diag_push(out, NP_C1_SEV_WARNING,
                                          b->start_line + n_content, "MM-DIR",
                                          "块 B%d 方向 \"%s\" 可能不被预览子集支持"
                                          "（TD/TB/LR/BT/RL）", bi, dir);
                        }
                    }
                } else {
                    diag_push(out, NP_C1_SEV_ERROR, b->start_line + n_content,
                              "MM-TYPE",
                              "块 B%d 首行不是 graph/flowchart，预览将回退为代码块",
                              bi);
                    header_ok = true; /* 只报一次首行错误 */
                }
            }
            else if (istart(q, (int)strlen(q), "subgraph") ||
                     istart(q, (int)strlen(q), "classDef") ||
                     istart(q, (int)strlen(q), "class ") ||
                     istart(q, (int)strlen(q), "style") ||
                     istart(q, (int)strlen(q), "click")) {
                diag_push(out, NP_C1_SEV_WARNING, b->start_line + n_content,
                          "MM-DIRECTIVE",
                          "块 B%d 行 %d 的指令预览子集不支持，将被忽略",
                          bi, n_content);
            }
            else {
                /* 括号配对检查 */
                int sb = 0, pa = 0, cb = 0, j;
                bool bare_arrow = false;
                for (j = 0; q[j]; ++j) {
                    if (q[j] == '[') ++sb;
                    else if (q[j] == ']') --sb;
                    else if (q[j] == '(') ++pa;
                    else if (q[j] == ')') --pa;
                    else if (q[j] == '{') ++cb;
                    else if (q[j] == '}') --cb;
                    else if (q[j] == '-' && q[j + 1] == '>') {
                        if (j == 0 || (q[j - 1] != '-' && q[j - 1] != '.'))
                            bare_arrow = true;
                    }
                }
                if (sb != 0 || pa != 0 || cb != 0)
                    diag_push(out, NP_C1_SEV_ERROR, b->start_line + n_content,
                              "MM-BRACKET",
                              "块 B%d 行 %d 节点形状括号不配对 [(%ld %ld %ld)",
                              bi, n_content, (long)sb, (long)pa, (long)cb);
                if (bare_arrow)
                    diag_push(out, NP_C1_SEV_WARNING, b->start_line + n_content,
                              "MM-ARROW",
                              "块 B%d 行 %d 存在裸 \"->\"：合法箭头为 --> / --- / "
                              "-.-> / ==>", bi, n_content);
            }
            if (!ln) break;
            save = ln + 1;
            if (!*save && ln) break;
        }
        if (n_content == 0)
            diag_push(out, NP_C1_SEV_ERROR, b->start_line + 1, "MM-EMPTY",
                      "块 B%d 为空图，预览将回退为代码块", bi);
        if (b->end_line == 0)
            diag_push(out, NP_C1_SEV_WARNING, b->start_line, "MM-FENCE",
                      "块 B%d 的 ```mermaid 围栏未闭合", bi);
    }
    return NP_C1_OK;
}

int np_c1_mm_context(const np_c1_mmlist_t *ml, const np_c1_diaglist_t *dl,
                     char *out, size_t cap)
{
    int i, used = 0;
    if (!ml || !out || cap == 0) return NP_C1_ERR_ARG;
    if (ml->n == 0) return NP_C1_ERR_EMPTY;
    used += snprintf(out + used, cap - (size_t)used,
                     "以下是文档中的 Mermaid 图源码与静态校验诊断。"
                     "请给出修复后的完整图源码（可直接整体替换）。\n\n"
                     "--- 诊断 ---\n");
    if (dl && dl->n > 0) {
        for (i = 0; i < dl->n; ++i) {
            if ((size_t)used >= cap - 1) break;
            used += snprintf(out + used, cap - (size_t)used,
                             "[%s] %s\n", np_c1_severity_name(dl->items[i].severity),
                             dl->items[i].message);
        }
    } else {
        used += snprintf(out + used, cap - (size_t)used, "（无）\n");
    }
    for (i = 0; i < ml->n; ++i) {
        const np_c1_mm_block_t *b = &ml->blocks[i];
        int show = b->content_len;
        if ((size_t)used >= cap - 1) break;
        if (show > (int)sizeof b->text - 1) show = (int)sizeof b->text - 1;
        used += snprintf(out + used, cap - (size_t)used,
                         "\n--- 块 B%d（第 %d 行起）---\n%.*s\n",
                         i, b->start_line, show, b->text);
    }
    used += snprintf(out + used, cap - (size_t)used,
                     "\n--- 要求 ---\n"
                     "1. 只输出修复后的 Mermaid 源码，保留 ```mermaid 围栏。\n"
                     "2. 首行必须是 graph 或 flowchart（如 graph TD）。\n"
                     "3. 不使用 subgraph/classDef/style/click（预览子集不支持）。\n"
                     "4. 节点形状括号必须配对。\n");
    return used;
}

/* ------------------------------------------------------ HTML 元素定位 -- */
/* 在 [ls, ls+llen) 内查找标签 <name...>，返回 '>' 后位置或 NULL。 */
static const char *find_tag(const char *ls, int llen, const char *name,
                            int name_len, int *tag_start)
{
    const char *p = ls, *end = ls + llen;
    while (p < end) {
        const char *lt = memchr(p, '<', (size_t)(end - p));
        if (!lt) return NULL;
        if (lt + 1 + name_len <= end &&
            nicmp(lt + 1, name, (size_t)name_len) == 0) {
            char nx = (lt + 1 + name_len < end) ? lt[1 + name_len] : '\0';
            if (nx == ' ' || nx == '>' || nx == '\t' || nx == '\n' || nx == '/') {
                const char *gt = memchr(lt, '>', (size_t)(end - lt));
                if (tag_start) *tag_start = (int)(lt - ls);
                if (!gt) return NULL; /* 跨行标签：跳过 */
                return gt + 1;
            }
        }
        p = lt + 1;
    }
    return NULL;
}

/* 提取属性值 attr="value" / attr='value' / attr=value。 */
static void attr_value(const char *tag, int tag_len, const char *attr,
                       char *out, size_t cap)
{
    const char *p = tag, *end = tag + tag_len;
    int alen = (int)strlen(attr);
    out[0] = '\0';
    while (p < end) {
        const char *hit = memchr(p, attr[0], (size_t)(end - p));
        if (!hit || hit + alen > end) return;
        if (alen > 0 && hit + alen <= end &&
            nicmp(hit, attr, (size_t)alen) == 0 &&
            (hit > tag) && (hit[-1] == ' ' || hit[-1] == '\t'))             {
                const char *v = hit + alen;
                char quote = 0;
                while (v < end && (*v == ' ' || *v == '\t' || *v == '=')) ++v;
                if (v < end && (*v == '"' || *v == '\'')) { quote = *v++; }
                {
                const char *vs = v;
                while (v < end && ((quote && *v != quote) ||
                                   (!quote && *v != ' ' && *v != '>' && *v != '\t')))
                    ++v;
                if (v > vs) {
                    size_t n = (size_t)(v - vs);
                    if (n >= cap) n = cap - 1;
                    memcpy(out, vs, n);
                    out[n] = '\0';
                }
                return;
            }
        }
        p = hit + 1;
    }
}

np_c1_status_t np_c1_html_scan(const char *text, size_t len, np_c1_elements_t *out)
{
    size_t p = 0;
    int line_no = 1;
    static const char *heads[6] = { "h1", "h2", "h3", "h4", "h5", "h6" };
    int hi;
    if (!out) return NP_C1_ERR_ARG;
    memset(out, 0, sizeof *out);
    out->candidate = true;
    scpy(out->source, sizeof out->source, "html-scan");
    if (!text) return NP_C1_ERR_ARG;
    if (len == 0) return NP_C1_ERR_EMPTY;
    while (p < len) {
        const char *ls = text + p;
        size_t e = p;
        int llen;
        while (e < len && text[e] != '\n') ++e;
        llen = (int)(e - p);
        if (llen > 0 && ls[llen - 1] == '\r') --llen;
        /* h1..h6 / img / a / section / div */
        for (hi = 0; hi < 6; ++hi) {
            int ts;
            const char *after = find_tag(ls, llen, heads[hi], 2, &ts);
            if (after) {
                int tag_len = (int)(after - (ls + ts));
                const char *ct = memchr(after, '<', (size_t)(ls + llen - after));
                int body_len = ct ? (int)(ct - after) : 0;
                char body[NP_C1_MAX_TITLE];
                np_c1_el_t *el;
                if (out->n >= NP_C1_MAX_ITEMS) { out->truncated = true; break; }
                if (body_len < 0) body_len = 0;
                if (body_len >= (int)sizeof body) body_len = (int)sizeof body - 1;
                memcpy(body, after, (size_t)body_len);
                body[body_len] = '\0';
                el = &out->items[out->n++];
                memset(el, 0, sizeof *el);
                el->kind = NP_C1_EL_HEADING;
                scpy(el->label, sizeof el->label, trim_inplace(body));
                el->line = line_no;
                el->offset = (int)p + ts;
                el->len = tag_len;
                snprintf(el->attr, sizeof el->attr, "h%d", hi + 1);
            }
        }
        {
            int ts;
            const char *after = find_tag(ls, llen, "img", 3, &ts);
            if (after) {
                int tag_len = (int)(after - (ls + ts));
                np_c1_el_t *el;
                if (out->n < NP_C1_MAX_ITEMS) {
                    el = &out->items[out->n++];
                    memset(el, 0, sizeof *el);
                    el->kind = NP_C1_EL_IMAGE;
                    attr_value(ls + ts, tag_len, "alt", el->label, sizeof el->label);
                    if (!el->label[0])
                        scpy(el->label, sizeof el->label, "(无 alt)");
                    attr_value(ls + ts, tag_len, "src", el->attr, sizeof el->attr);
                    el->line = line_no;
                    el->offset = (int)p + ts;
                    el->len = tag_len;
                } else out->truncated = true;
            }
        }
        {
            int ts;
            const char *after = find_tag(ls, llen, "a", 1, &ts);
            if (after) {
                int tag_len = (int)(after - (ls + ts));
                np_c1_el_t *el;
                if (out->n < NP_C1_MAX_ITEMS) {
                    el = &out->items[out->n++];
                    memset(el, 0, sizeof *el);
                    el->kind = NP_C1_EL_LINK;
                    {
                        const char *ct = memchr(after, '<', (size_t)(ls + llen - after));
                        int body_len = ct ? (int)(ct - after) : 0;
                        if (body_len < 0) body_len = 0;
                        if (body_len >= (int)sizeof el->label)
                            body_len = (int)sizeof el->label - 1;
                        memcpy(el->label, after, (size_t)body_len);
                        el->label[body_len] = '\0';
                        (void)trim_inplace(el->label);
                    }
                    attr_value(ls + ts, tag_len, "href", el->attr, sizeof el->attr);
                    el->line = line_no;
                    el->offset = (int)p + ts;
                    el->len = tag_len;
                } else out->truncated = true;
            }
        }
        {
            static const char *secs[2] = { "section", "div" };
            int si;
            for (si = 0; si < 2; ++si) {
                int ts;
                const char *after = find_tag(ls, llen, secs[si],
                                             (int)strlen(secs[si]), &ts);
                if (after) {
                    int tag_len = (int)(after - (ls + ts));
                    char idv[NP_C1_MAX_TITLE];
                    attr_value(ls + ts, tag_len, "id", idv, sizeof idv);
                    if (idv[0] && out->n < NP_C1_MAX_ITEMS) {
                        np_c1_el_t *el = &out->items[out->n++];
                        memset(el, 0, sizeof *el);
                        el->kind = NP_C1_EL_SECTION;
                        scpy(el->label, sizeof el->label, idv);
                        scpy(el->attr, sizeof el->attr, secs[si]);
                        el->line = line_no;
                        el->offset = (int)p + ts;
                        el->len = tag_len;
                    } else if (!idv[0] && out->n >= NP_C1_MAX_ITEMS)
                        out->truncated = true;
                }
            }
        }
        ++line_no;
        p = e + 1;
    }
    if (out->n == 0) return NP_C1_ERR_EMPTY;
    return NP_C1_OK;
}

int np_c1_html_context(const np_c1_elements_t *el, const char *instruction,
                       char *out, size_t cap)
{
    int i, used = 0;
    if (!el || !out || cap == 0) return NP_C1_ERR_ARG;
    if (el->n == 0) return NP_C1_ERR_EMPTY;
    used += snprintf(out + used, cap - (size_t)used,
                     "以下是当前 HTML 文档的结构元素清单。请按用户意图给出样式或"
                     "结构调整建议（AI Diff 展示，逐条确认后应用）。\n\n"
                     "--- 元素 ---\n");
    for (i = 0; i < el->n; ++i) {
        if ((size_t)used >= cap - 1) break;
        used += snprintf(out + used, cap - (size_t)used,
                         "%d| %s | 行 %d | %s%s%s\n",
                         i, np_c1_el_kind_name(el->items[i].kind),
                         el->items[i].line, el->items[i].label,
                         el->items[i].attr[0] ? " [" : "",
                         el->items[i].attr);
    }
    if (instruction && instruction[0])
        used += snprintf(out + used, cap - (size_t)used,
                         "\n--- 用户意图 ---\n%s\n", instruction);
    used += snprintf(out + used, cap - (size_t)used,
                     "\n--- 要求 ---\n"
                     "只输出需要修改的源码片段（old 片段 → new 片段），"
                     "供 Diff 审查，不要解释。\n");
    return used;
}

/* ---------------------------------------------------- LaTeX l.NN 日志 -- */
np_c1_status_t np_c1_tex_log(const char *log, np_c1_diaglist_t *out)
{
    const char *p;
    char pending[NP_C1_MAX_MSG];
    bool has_pending = false;
    if (!out) return NP_C1_ERR_ARG;
    diaglist_reset(out, "tex-log");
    if (!log) return NP_C1_ERR_ARG;
    if (!log[0]) return NP_C1_ERR_EMPTY;
    pending[0] = '\0';
    p = log;
    while (*p) {
        const char *e = strchr(p, '\n');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        char line[512];
        char *q;
        if (n >= sizeof line) n = sizeof line - 1;
        memcpy(line, p, n);
        line[n] = '\0';
        p = e ? e + 1 : p + n;
        q = trim_inplace(line);
        if (strncmp(q, "! LaTeX Error:", 14) == 0) {
            diag_push(out, NP_C1_SEV_ERROR, 0, "TEX-ERR", "%s",
                      trim_inplace((char *)(q + 14)));
        } else if (strncmp(q, "LaTeX Error:", 12) == 0) {
            diag_push(out, NP_C1_SEV_ERROR, 0, "TEX-ERR", "%s",
                      trim_inplace((char *)(q + 12)));
        } else if (strncmp(q, "LaTeX Warning:", 14) == 0 ||
                   strncmp(q, "! LaTeX Warning:", 16) == 0) {
            diag_push(out, NP_C1_SEV_WARNING, 0, "TEX-WARN", "%s",
                      trim_inplace((char *)(q[0] == '!' ? q + 16 : q + 14)));
        } else if (strncmp(q, "Runaway argument?", 17) == 0) {
            diag_push(out, NP_C1_SEV_ERROR, 0, "TEX-RUNAWAY",
                      "Runaway argument（参数未闭合）");
        } else if (q[0] == '!' && q[1] == ' ') {
            scpy(pending, sizeof pending, q + 2);
            has_pending = true;
            /* Emergency stop 等无 l.NN 跟随的致命错误：立即入账。 */
            if (strncmp(q + 2, "Emergency stop", 14) == 0 ||
                strncmp(q + 2, "Fatal error", 11) == 0) {
                diag_push(out, NP_C1_SEV_ERROR, 0, "TEX-FATAL", "%s", pending);
                has_pending = false;
            }
        } else if (q[0] == 'l' && q[1] == '.') {
            int ln = atoi(q + 2);
            if (ln > 0 && has_pending)
                diag_push(out, NP_C1_SEV_ERROR, ln, "TEX-LNN", "%s", pending);
            else if (ln > 0)
                diag_push(out, NP_C1_SEV_ERROR, ln, "TEX-LNN", "编译错误");
            has_pending = false;
        }
    }
    if (out->n == 0) return NP_C1_ERR_EMPTY;
    return NP_C1_OK;
}
