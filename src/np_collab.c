/* np_collab.c — D3: 协作评审（数据层）。见头文件说明。 */
#include "np_collab.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "np_integrity.h"      /* np_sha256 */

/* ---------------- 小工具 ---------------- */

/* 大小写不敏感子串（与 np_c4timeline.c 同款自写实现）。 */
static int cl_nicmp(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        unsigned char ca = (unsigned char)a[i];
        unsigned char cb = (unsigned char)b[i];
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb) return ca < cb ? -1 : 1;
        if (ca == '\0') return 0;
    }
    return 0;
}

static bool cl_contains_ci(const char *hay, const char *needle)
{
    size_t nl = strlen(needle);
    if (!nl) return true;
    for (; *hay; hay++)
        if (cl_nicmp(hay, needle, nl) == 0) return true;
    return false;
}

/* 清洗：'|' ';' → '/'（序列化保留字），'\r' '\n' → ' '（单行安全）。
 * 只处理 src 的前 n 字节；超长截断到 cap-1（描述性文本，截断无害）。 */
static void cl_sanitize_n(char *dst, size_t cap, const char *src, size_t n)
{
    size_t o = 0;
    for (size_t i = 0; i < n && src[i] && o + 1 < cap; i++) {
        char c = src[i];
        if (c == '\r' || c == '\n') c = ' ';
        else if (c == '|' || c == ';') c = '/';
        dst[o++] = c;
    }
    dst[o] = '\0';
}

static void cl_sanitize(char *dst, size_t cap, const char *src)
{
    cl_sanitize_n(dst, cap, src, (size_t)-1);
}

/* 文本总行数：'\n' 计数；末尾无换行时补一行（有尾换行不额外计空行）。 */
static long cl_line_count(const char *text, size_t len)
{
    if (!text || len == 0) return 0;
    long lines = 0;
    for (size_t i = 0; i < len; i++)
        if (text[i] == '\n') lines++;
    if (text[len - 1] != '\n') lines++;
    return lines;
}

void np_collab_init(np_collab_list_t *rl)
{
    if (rl) memset(rl, 0, sizeof *rl);
}

/* ---------------- 新增 ---------------- */

bool np_collab_add(np_collab_list_t *rl, const char *author,
                   const char *doc_name, unsigned uid, long rev,
                   const char *text, size_t text_len,
                   long line_start, long line_end,
                   long byte_start, long byte_end,
                   const char *body, long ts, long *out_id)
{
    if (!rl || !author || !author[0] || !doc_name || !doc_name[0] ||
        !body || !body[0] || !text || text_len == 0)
        return false;
    if (rl->n >= NP_COLLAB_MAX) return false;      /* 满员拒绝，不挤旧评审 */

    /* 字节区间 fail-closed 校验 */
    if (byte_start < 0 || byte_end < byte_start ||
        (size_t)byte_end > text_len)
        return false;
    /* 行区间 fail-closed 校验（含总行数上界） */
    long total = cl_line_count(text, text_len);
    if (line_start < 1 || line_end < line_start || line_end > total)
        return false;

    if (rl->n > 0)
        memmove(&rl->t[1], &rl->t[0], sizeof(np_collab_t) * (size_t)rl->n);
    rl->n++;
    np_collab_t *t = &rl->t[0];
    memset(t, 0, sizeof *t);

    t->id = rl->next_id++;
    t->ts = ts;
    t->ts_resolved = 0;
    t->status = NP_COLLAB_OPEN;
    t->uid = uid;
    cl_sanitize(t->doc_name, sizeof t->doc_name, doc_name);
    cl_sanitize(t->author, sizeof t->author, author);
    cl_sanitize(t->body, sizeof t->body, body);
    t->rev = rev;
    t->len = (long)text_len;
    t->line_start = line_start;
    t->line_end = line_end;
    t->byte_start = byte_start;
    t->byte_end = byte_end;

    /* 内容指纹：SHA-256 前 16 hex（与 C4 同范式） */
    {
        unsigned char dg[32];
        np_sha256(text, text_len, dg);
        for (int i = 0; i < 8; i++)
            snprintf(t->hash16 + i * 2, 3, "%02x", dg[i]);
    }
    /* 锚定摘录：选区文本清洗后前缀（空选区 → 空，锚校验只看指纹） */
    if (byte_end > byte_start)
        cl_sanitize_n(t->quoted, sizeof t->quoted,
                      text + byte_start, (size_t)(byte_end - byte_start));

    if (out_id) *out_id = t->id;
    return true;
}

/* ---------------- 状态流转 / 删除 ---------------- */

static int cl_find(const np_collab_list_t *rl, long id)
{
    if (!rl) return -1;
    for (int i = 0; i < rl->n; i++)
        if (rl->t[i].id == id) return i;
    return -1;
}

bool np_collab_resolve(np_collab_list_t *rl, long id, long ts)
{
    int i = cl_find(rl, id);
    if (i < 0) return false;
    rl->t[i].status = NP_COLLAB_RESOLVED;
    rl->t[i].ts_resolved = ts;
    return true;
}

bool np_collab_reopen(np_collab_list_t *rl, long id)
{
    int i = cl_find(rl, id);
    if (i < 0) return false;
    rl->t[i].status = NP_COLLAB_OPEN;
    rl->t[i].ts_resolved = 0;
    return true;
}

bool np_collab_delete(np_collab_list_t *rl, long id)
{
    int i = cl_find(rl, id);
    if (i < 0) return false;
    if (i < rl->n - 1)
        memmove(&rl->t[i], &rl->t[i + 1],
                sizeof(np_collab_t) * (size_t)(rl->n - 1 - i));
    rl->n--;
    memset(&rl->t[rl->n], 0, sizeof(np_collab_t));
    return true;
}

/* ---------------- 锚校验 ---------------- */

int np_collab_anchor_check(const np_collab_t *t,
                           const char *text, size_t text_len)
{
    if (!t || !text || text_len == 0) return NP_COLLAB_STALE;

    /* 当前指纹 */
    unsigned char dg[32];
    np_sha256(text, text_len, dg);
    char cur[NP_COLLAB_HASH16];
    for (int i = 0; i < 8; i++)
        snprintf(cur + i * 2, 3, "%02x", dg[i]);
    if (strcmp(cur, t->hash16) == 0) return NP_COLLAB_FRESH;

    /* 指纹不符：字节区间仍须落在当前文本内，且内容与摘录一致 */
    size_t qn = strlen(t->quoted);
    if (qn == 0) return NP_COLLAB_STALE;           /* 空摘录无法复核 */
    if (t->byte_start < 0 || (size_t)t->byte_start >= text_len)
        return NP_COLLAB_STALE;
    if ((size_t)t->byte_start + qn > text_len)
        return NP_COLLAB_STALE;
    if (memcmp(text + t->byte_start, t->quoted, qn) != 0)
        return NP_COLLAB_STALE;
    return NP_COLLAB_DRIFTED;
}

/* ---------------- 搜索 / 统计 ---------------- */

int np_collab_search(const np_collab_list_t *rl, const char *query,
                     int *out_idx, int cap)
{
    if (!rl || !out_idx || cap <= 0) return 0;
    int m = 0;
    for (int i = 0; i < rl->n && m < cap; i++) {
        const np_collab_t *t = &rl->t[i];
        bool hit = !query || !query[0] ||
                   cl_contains_ci(t->doc_name, query) ||
                   cl_contains_ci(t->author, query) ||
                   cl_contains_ci(t->body, query);
        if (hit) out_idx[m++] = i;
    }
    return m;
}

void np_collab_counts(const np_collab_list_t *rl,
                      int *open_n, int *resolved_n)
{
    int o = 0, r = 0;
    if (rl)
        for (int i = 0; i < rl->n; i++) {
            if (rl->t[i].status == NP_COLLAB_RESOLVED) r++;
            else o++;
        }
    if (open_n) *open_n = o;
    if (resolved_n) *resolved_n = r;
}

/* ---------------- 持久化 ---------------- */

static bool cl_pack(const np_collab_t *t, char *out, size_t cap)
{
    int w = snprintf(out, cap,
                     "%ld|%ld|%ld|%d|%u|%s|%s|%ld|%ld|%s|%ld|%ld|%ld|%ld|%s|%s",
                     t->id, t->ts, t->ts_resolved, t->status, t->uid,
                     t->doc_name, t->author, t->rev, t->len,
                     t->hash16[0] ? t->hash16 : "-",
                     t->line_start, t->line_end, t->byte_start, t->byte_end,
                     t->quoted, t->body);
    return w >= 0 && (size_t)w < cap;
}

bool np_collab_save(const np_collab_list_t *rl, char *out, size_t cap)
{
    if (!rl || !out || cap == 0) return false;
    out[0] = '\0';
    size_t pos = 0;
    for (int i = 0; i < rl->n; i++) {
        char seg[NP_COLLAB_SER_CAP];
        if (!cl_pack(&rl->t[i], seg, sizeof seg)) return false;
        size_t len = strlen(seg);
        if (pos + len + 2 >= cap) return false;    /* 整体拒绝，不截断 */
        if (pos) out[pos++] = ';';
        memcpy(out + pos, seg, len + 1);
        pos += len;
    }
    return true;
}

static bool cl_parse_long(const char *s, long *out, bool nonneg)
{
    if (!s || !s[0]) return false;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (!end || *end != '\0') return false;
    if (nonneg && v < 0) return false;
    *out = v;
    return true;
}

bool np_collab_load(np_collab_list_t *rl, const char *s)
{
    if (!rl || !s) return false;
    np_collab_list_t tmp;
    np_collab_init(&tmp);
    if (!s[0]) { *rl = tmp; return true; }         /* 空串 = 空列表 */

    char buf[NP_COLLAB_SAVE_CAP];
    if (strlen(s) >= sizeof buf) return false;     /* 整体拒绝，不截断 */
    memcpy(buf, s, strlen(s) + 1);

    char *p = buf;
    while (p) {
        char *seg = p;
        char *next = strchr(p, ';');
        if (next) { *next = '\0'; next++; }

        /* seg: 16 段 */
        char *f[16];
        int nf = 0;
        char *fp = seg;
        for (;;) {
            if (nf >= 16) return false;
            f[nf++] = fp;
            char *bar = strchr(fp, '|');
            if (!bar) break;
            *bar = '\0';
            fp = bar + 1;
        }
        if (nf != 16) return false;
        if (!f[5][0] || !f[6][0] || !f[15][0]) return false;   /* doc/author/body 必填 */
        if (strlen(f[5]) >= NP_COLLAB_DOC_CAP) return false;
        if (strlen(f[6]) >= NP_COLLAB_AUTHOR_CAP) return false;
        if (strlen(f[14]) >= NP_COLLAB_QUOTE_CAP) return false;
        if (strlen(f[15]) >= NP_COLLAB_BODY_CAP) return false;
        if (strlen(f[9]) >= NP_COLLAB_HASH16 && strcmp(f[9], "-") != 0)
            return false;

        long id, ts, tsr, status, uid, rev, len, ls, le, bs, be;
        if (!cl_parse_long(f[0], &id, true)) return false;
        if (!cl_parse_long(f[1], &ts, true)) return false;
        if (!cl_parse_long(f[2], &tsr, true)) return false;
        if (!cl_parse_long(f[3], &status, false)) return false;
        if (status != NP_COLLAB_OPEN && status != NP_COLLAB_RESOLVED)
            return false;
        if (!cl_parse_long(f[4], &uid, true)) return false;
        if (!cl_parse_long(f[7], &rev, true)) return false;
        if (!cl_parse_long(f[8], &len, true)) return false;
        if (!cl_parse_long(f[10], &ls, true) || ls < 1) return false;
        if (!cl_parse_long(f[11], &le, true) || le < ls) return false;
        if (!cl_parse_long(f[12], &bs, true)) return false;
        if (!cl_parse_long(f[13], &be, true) || be < bs) return false;

        if (tmp.n >= NP_COLLAB_MAX) return false;  /* 超量整体拒绝 */
        np_collab_t *t = &tmp.t[tmp.n++];
        memset(t, 0, sizeof *t);
        t->id = id;
        t->ts = ts;
        t->ts_resolved = tsr;
        t->status = (int)status;
        t->uid = (unsigned)uid;
        cl_sanitize(t->doc_name, sizeof t->doc_name, f[5]);
        cl_sanitize(t->author, sizeof t->author, f[6]);
        t->rev = rev;
        t->len = len;
        if (strcmp(f[9], "-") != 0)
            snprintf(t->hash16, sizeof t->hash16, "%s", f[9]);
        t->line_start = ls;
        t->line_end = le;
        t->byte_start = bs;
        t->byte_end = be;
        snprintf(t->quoted, sizeof t->quoted, "%s", f[14]);
        cl_sanitize(t->body, sizeof t->body, f[15]);
        if (t->id >= tmp.next_id) tmp.next_id = t->id + 1;
        p = next;
    }
    *rl = tmp;
    return true;
}

/* ---------------- 枚举名 ---------------- */

const char *np_collab_status_name(int status)
{
    switch (status) {
    case NP_COLLAB_OPEN:     return "待处理";
    case NP_COLLAB_RESOLVED: return "已解决";
    default:                 return "未知";
    }
}

const char *np_collab_verdict_name(int verdict)
{
    switch (verdict) {
    case NP_COLLAB_FRESH:   return "指纹吻合（文档未变）";
    case NP_COLLAB_DRIFTED: return "文档已改（摘录仍可定位）";
    default:                return "无法定位（已失效）";
    }
}
