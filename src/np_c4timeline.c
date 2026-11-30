/* np_c4timeline.c — C4: 持久化 AI 时间线（数据层）。见头文件说明。 */
#include "np_c4timeline.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "np_integrity.h"      /* np_sha256 */

#ifdef _WIN32
#include <direct.h>            /* _mkdir */
#define C4_MKDIR(d) _mkdir(d)
/* fopen 在 MSVC /W4 下触发 C4996；用 fopen_s 包装（与 np_t8audit.c 一致）。 */
static FILE *c4_fopen(const char *path, const char *mode)
{
    FILE *fp = NULL;
    if (fopen_s(&fp, path, mode) != 0) return NULL;
    return fp;
}
#else
#include <sys/stat.h>
#define C4_MKDIR(d) mkdir(d, 0777)
static FILE *c4_fopen(const char *path, const char *mode) { return fopen(path, mode); }
#endif

/* ---------------- 小工具 ---------------- */

/* 大小写不敏感子串（POSIX strncasecmp 不可移植，自写）。 */
static int c4_nicmp(const char *a, const char *b, size_t n)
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

static bool c4_contains_ci(const char *hay, const char *needle)
{
    size_t nl = strlen(needle);
    if (!nl) return true;
    for (; *hay; hay++)
        if (c4_nicmp(hay, needle, nl) == 0) return true;
    return false;
}

/* doc_name/action 清洗：序列化保留字 '|' ';' 替换为 '/'。超长截断到 cap-1
 * （字段是描述性文本，截断无害；与快照/版本号不同，不存在歧义）。 */
static void c4_sanitize(char *dst, size_t cap, const char *src)
{
    size_t o = 0;
    for (size_t i = 0; src[i] && o + 1 < cap; i++)
        dst[o++] = (src[i] == '|' || src[i] == ';') ? '/' : src[i];
    dst[o] = '\0';
}

void np_c4_init(np_c4_timeline_t *tl)
{
    if (tl) memset(tl, 0, sizeof *tl);
}

/* ---------------- 快照文件 ---------------- */

/* 生成唯一快照文件名：c4ck_<ts>_<uid>_<n>.txt，n 为时间线尾序号。
 * 同秒同 uid 极小概率撞名 → 撞名时探测存在并递增 n。 */
static void c4_ckpt_path(char *out, size_t cap, const char *ckpt_dir,
                         long ts, unsigned uid, const np_c4_timeline_t *tl)
{
    char name[NP_C4_CKPT_CAP];
    char full[1024];
    for (int attempt = 0; attempt < 8; attempt++) {
        int n = tl ? tl->n + attempt : attempt;
        snprintf(name, sizeof name, "c4ck_%ld_%u_%d.txt", ts, uid, n);
        snprintf(full, sizeof full, "%s/%s", ckpt_dir, name);
        FILE *probe = c4_fopen(full, "rb");
        if (probe) { fclose(probe); continue; }   /* 已存在 → 换名 */
        snprintf(out, cap, "%s", name);
        return;
    }
    snprintf(out, cap, "c4ck_%ld_%u_x.txt", ts, uid);   /* 兜底（几乎不可达） */
}

/* ---------------- 记录 ---------------- */

bool np_c4_record(np_c4_timeline_t *tl, const char *ckpt_dir,
                  const char *doc_name, unsigned uid,
                  const char *source, const char *action,
                  long rev_before, const char *before_text, size_t before_len,
                  long ts)
{
    if (!tl || !doc_name || !doc_name[0] || !source || !source[0])
        return false;

    /* 满时丢最旧（尾部），其余整体后移一格。 */
    if (tl->n >= NP_C4_MAX) {
        memmove(&tl->e[1], &tl->e[0],
                sizeof(np_c4_entry_t) * (size_t)(NP_C4_MAX - 1));
        tl->n = NP_C4_MAX;
        memset(&tl->e[0], 0, sizeof tl->e[0]);
    } else {
        memmove(&tl->e[1], &tl->e[0],
                sizeof(np_c4_entry_t) * (size_t)tl->n);
        tl->n++;
    }
    np_c4_entry_t *e = &tl->e[0];
    memset(e, 0, sizeof *e);
    e->ts = ts;
    e->uid = uid;
    c4_sanitize(e->doc_name, sizeof e->doc_name, doc_name);
    c4_sanitize(e->source, sizeof e->source, source);
    c4_sanitize(e->action, sizeof e->action, action ? action : "");
    e->rev_before = rev_before;
    e->before_len = (long)before_len;

    /* 改前 SHA-256 前 16 hex（revision 之外的独立指纹） */
    if (before_text && before_len > 0) {
        unsigned char dg[32];
        np_sha256(before_text, before_len, dg);
        for (int i = 0; i < 8; i++)
            snprintf(e->hash16 + i * 2, 3, "%02x", dg[i]);
    }

    /* 检查点快照：尽力而为；失败/超限 → 无 ckpt（记录仍成立） */
    if (ckpt_dir && ckpt_dir[0] && before_text && before_len > 0 &&
        before_len <= NP_C4_SNAP_MAX) {
        char name[NP_C4_CKPT_CAP];
        char path[1024];
        c4_ckpt_path(name, sizeof name, ckpt_dir, ts, uid, tl);
        snprintf(path, sizeof path, "%s/%s", ckpt_dir, name);
        FILE *f = c4_fopen(path, "wb");
        if (f) {
            bool ok = fwrite(before_text, 1, before_len, f) == before_len;
            fclose(f);
            if (ok)
                snprintf(e->ckpt, sizeof e->ckpt, "%s", name);
            else
                remove(path);
        }
    }
    return true;
}

/* ---------------- 搜索 ---------------- */

int np_c4_search(const np_c4_timeline_t *tl, const char *query,
                 int *out_idx, int cap)
{
    if (!tl || !out_idx || cap <= 0) return 0;
    int m = 0;
    for (int i = 0; i < tl->n && m < cap; i++) {
        const np_c4_entry_t *e = &tl->e[i];
        bool hit = !query || !query[0] ||
                   c4_contains_ci(e->doc_name, query) ||
                   c4_contains_ci(e->source, query) ||
                   c4_contains_ci(e->action, query);
        if (hit) out_idx[m++] = i;
    }
    return m;
}

/* ---------------- 检查点读取 ---------------- */

bool np_c4_checkpoint_load(const np_c4_entry_t *e, const char *ckpt_dir,
                           char *out, size_t cap, size_t *out_len)
{
    if (!e || !ckpt_dir || !ckpt_dir[0] || !out || cap < 2) return false;
    if (!e->ckpt[0]) return false;                 /* 无快照 → fail-closed */
    if ((size_t)e->before_len <= 0 ||
        (size_t)e->before_len >= cap ||            /* 装不下（含 NUL）→ 拒绝 */
        (size_t)e->before_len > NP_C4_SNAP_MAX)
        return false;
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", ckpt_dir, e->ckpt);
    FILE *f = c4_fopen(path, "rb");
    if (!f) return false;                          /* 文件缺失 → fail-closed */
    size_t n = (size_t)e->before_len;
    if (fread(out, 1, n, f) != n) { fclose(f); return false; }
    fclose(f);
    out[n] = '\0';
    if (out_len) *out_len = n;
    return true;
}

/* ---------------- 持久化 ---------------- */

static bool c4_entry_pack(const np_c4_entry_t *e, char *out, size_t cap)
{
    int w = snprintf(out, cap, "%ld|%u|%s|%s|%s|%ld|%ld|%s|%s",
                     e->ts, e->uid, e->doc_name, e->source, e->action,
                     e->rev_before, e->before_len,
                     e->hash16[0] ? e->hash16 : "-", e->ckpt);
    return w >= 0 && (size_t)w < cap;
}

bool np_c4_save(const np_c4_timeline_t *tl, char *out, size_t cap)
{
    if (!tl || !out || cap == 0) return false;
    out[0] = '\0';
    size_t pos = 0;
    for (int i = 0; i < tl->n; i++) {
        char seg[512];
        if (!c4_entry_pack(&tl->e[i], seg, sizeof seg)) return false;
        size_t len = strlen(seg);
        if (pos + len + 2 >= cap) return false;    /* 整体拒绝，不截断 */
        if (pos) out[pos++] = ';';
        memcpy(out + pos, seg, len + 1);
        pos += len;
    }
    return true;
}

bool np_c4_load(np_c4_timeline_t *tl, const char *s)
{
    if (!tl || !s) return false;
    np_c4_timeline_t tmp;
    np_c4_init(&tmp);
    if (!s[0]) { *tl = tmp; return true; }         /* 空串 = 空时间线 */

    char buf[4096];
    if (strlen(s) >= sizeof buf) return false;     /* 整体拒绝，不截断 */
    memcpy(buf, s, strlen(s) + 1);

    char *p = buf;
    while (p) {
        char *seg = p;
        char *next = strchr(p, ';');
        if (next) { *next = '\0'; next++; }

        /* seg: ts|uid|doc|source|action|rev|len|hash|ckpt（9 段） */
        char *f[9];
        int nf = 0;
        char *fp = seg;
        for (;;) {
            if (nf >= 9) return false;
            f[nf++] = fp;
            char *bar = strchr(fp, '|');
            if (!bar) break;
            *bar = '\0';
            fp = bar + 1;
        }
        if (nf != 9) return false;
        if (!f[1][0] || !f[2][0] || !f[3][0]) return false;
        if (strlen(f[2]) >= sizeof tmp.e[0].doc_name) return false;
        if (strlen(f[3]) >= sizeof tmp.e[0].source) return false;
        if (strlen(f[4]) >= sizeof tmp.e[0].action) return false;
        if (strlen(f[7]) >= NP_C4_HASH16 && strcmp(f[7], "-") != 0)
            return false;
        if (strlen(f[8]) >= NP_C4_CKPT_CAP) return false;

        char *end = NULL;
        long ts = strtol(f[0], &end, 10);
        if (!end || *end != '\0') return false;
        end = NULL;
        long uid = strtol(f[1], &end, 10);
        if (!end || *end != '\0' || uid < 0) return false;
        end = NULL;
        long rev = strtol(f[5], &end, 10);
        if (!end || *end != '\0') return false;
        end = NULL;
        long blen = strtol(f[6], &end, 10);
        if (!end || *end != '\0' || blen < 0) return false;

        if (tmp.n >= NP_C4_MAX) return false;      /* 超量整体拒绝 */
        np_c4_entry_t *e = &tmp.e[tmp.n++];
        memset(e, 0, sizeof *e);
        e->ts = ts;
        e->uid = (unsigned)uid;
        c4_sanitize(e->doc_name, sizeof e->doc_name, f[2]);
        c4_sanitize(e->source, sizeof e->source, f[3]);
        c4_sanitize(e->action, sizeof e->action, f[4]);
        e->rev_before = rev;
        e->before_len = blen;
        if (strcmp(f[7], "-") != 0)
            snprintf(e->hash16, sizeof e->hash16, "%s", f[7]);
        snprintf(e->ckpt, sizeof e->ckpt, "%s", f[8]);
        p = next;
    }
    *tl = tmp;
    return true;
}
