/* np_multimodal.c — D1: 多模态上下文基础层。见头文件说明。 */
#include "np_multimodal.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "np_integrity.h"      /* np_sha256 */

#ifdef _WIN32
static FILE *mm_fopen(const char *path, const char *mode)
{
    FILE *fp = NULL;
    if (fopen_s(&fp, path, mode) != 0) return NULL;
    return fp;
}
#else
static FILE *mm_fopen(const char *path, const char *mode)
{
    return fopen(path, mode);
}
#endif

/* ---------------- 小工具 ---------------- */

static unsigned mm_be16(const unsigned char *p)
{
    return ((unsigned)p[0] << 8) | p[1];
}

static unsigned mm_be32(const unsigned char *p)
{
    return ((unsigned)p[0] << 24) | ((unsigned)p[1] << 16) |
           ((unsigned)p[2] << 8) | p[3];
}

static unsigned mm_le16(const unsigned char *p)
{
    return ((unsigned)p[1] << 8) | p[0];
}

static unsigned mm_le32(const unsigned char *p)
{
    return ((unsigned)p[3] << 24) | ((unsigned)p[2] << 16) |
           ((unsigned)p[1] << 8) | p[0];
}

static bool mm_dim_ok(long w, long h)
{
    return w > 0 && h > 0 && w <= NP_MM_DIM_MAX && h <= NP_MM_DIM_MAX;
}

void np_mm_init(np_mm_list_t *ml)
{
    if (ml) memset(ml, 0, sizeof *ml);
}

const char *np_mm_format_name(int fmt)
{
    switch (fmt) {
    case NP_MM_FMT_PNG:  return "PNG";
    case NP_MM_FMT_JPEG: return "JPEG";
    case NP_MM_FMT_GIF:  return "GIF";
    case NP_MM_FMT_BMP:  return "BMP";
    case NP_MM_FMT_WEBP: return "WebP";
    default:             return "未知";
    }
}

/* ---------------- 头部识别 / 宽高解析 ---------------- */

int np_mm_detect(const unsigned char *d, size_t n, long *w, long *h)
{
    if (!d || n < 4 || !w || !h) return 0;
    long W = 0, H = 0;
    int fmt = 0;

    /* PNG：8 字节签名 + IHDR 宽高（big-endian，位于偏移 16/20） */
    if (n >= 24 && memcmp(d, "\x89PNG\r\n\x1a\n", 8) == 0 &&
        memcmp(d + 12, "IHDR", 4) == 0) {
        W = (long)mm_be32(d + 16);
        H = (long)mm_be32(d + 20);
        fmt = NP_MM_FMT_PNG;
    }
    /* JPEG：跳过 SOI/独立标记，扫描 SOF0..SOF15（排除 DHT/JPG/DAC） */
    else if (n >= 4 && d[0] == 0xFF && d[1] == 0xD8) {
        size_t p = 2;
        while (p + 4 <= n) {
            if (d[p] != 0xFF) { p++; continue; }
            while (p < n && d[p] == 0xFF) p++;
            if (p >= n) break;
            unsigned marker = d[p++];
            if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7) ||
                marker == 0xD8)
                continue;
            if (marker == 0xD9 || marker == 0xDA) break;  /* EOI/SOS：无 SOF */
            if (p + 2 > n) break;
            size_t seglen = mm_be16(d + p);
            if (seglen < 2 || p + seglen > n) break;      /* 截断 → fail-closed */
            if (marker >= 0xC0 && marker <= 0xCF &&
                marker != 0xC4 && marker != 0xC8 && marker != 0xCC &&
                seglen >= 7 && p + 7 <= n) {
                H = (long)mm_be16(d + p + 3);
                W = (long)mm_be16(d + p + 5);
                fmt = NP_MM_FMT_JPEG;
                break;
            }
            p += seglen;
        }
    }
    /* GIF87a / GIF89a：逻辑屏幕宽高（little-endian） */
    else if (n >= 10 && memcmp(d, "GIF8", 4) == 0 &&
             (d[4] == '7' || d[4] == '9') && d[5] == 'a') {
        W = (long)mm_le16(d + 6);
        H = (long)mm_le16(d + 8);
        fmt = NP_MM_FMT_GIF;
    }
    /* BMP：DIB 头（12 字节 core 用 16 位宽高；≥40 用 32 位有符号，高度取绝对值） */
    else if (n >= 26 && d[0] == 'B' && d[1] == 'M') {
        unsigned dib = mm_le32(d + 14);
        if (dib == 12 && n >= 26) {
            W = (long)mm_le16(d + 18);
            H = (long)mm_le16(d + 20);
            fmt = NP_MM_FMT_BMP;
        } else if (dib == 40 || dib == 52 || dib == 56 ||
                   dib == 108 || dib == 124) {
            W = (long)(int32_t)mm_le32(d + 18);
            long hh = (long)(int32_t)mm_le32(d + 22);
            H = hh < 0 ? -hh : hh;
            fmt = NP_MM_FMT_BMP;
        }
    }
    /* WebP：RIFF....WEBP + VP8X / VP8 / VP8L 三种宽高编码 */
    else if (n >= 20 && memcmp(d, "RIFF", 4) == 0 &&
             memcmp(d + 8, "WEBP", 4) == 0) {
        if (memcmp(d + 12, "VP8X", 4) == 0 && n >= 30) {
            W = 1 + (long)(d[24] | ((unsigned)d[25] << 8) |
                           ((unsigned)d[26] << 16));
            H = 1 + (long)(d[27] | ((unsigned)d[28] << 8) |
                           ((unsigned)d[29] << 16));
            fmt = NP_MM_FMT_WEBP;
        } else if (memcmp(d + 12, "VP8 ", 4) == 0 && n >= 30 &&
                   d[23] == 0x9d && d[24] == 0x01 && d[25] == 0x2a) {
            W = (long)(mm_be16(d + 26) & 0x3fff);
            H = (long)(mm_be16(d + 28) & 0x3fff);
            fmt = NP_MM_FMT_WEBP;
        } else if (memcmp(d + 12, "VP8L", 4) == 0 && n >= 25 &&
                   d[20] == 0x2f) {
            unsigned b0 = d[21], b1 = d[22], b2 = d[23], b3 = d[24];
            W = 1 + (long)(b0 | ((b1 & 0x3F) << 8));
            H = 1 + (long)(((b1 >> 6) & 3) | (b2 << 2) |
                           ((b3 & 0x3F) << 10));
            fmt = NP_MM_FMT_WEBP;
        }
    }

    if (!fmt || !mm_dim_ok(W, H)) return 0;   /* 非法/伪造头 → fail-closed */
    *w = W;
    *h = H;
    return fmt;
}

/* ---------------- 清单增删 ---------------- */

static bool mm_path_ok(const char *path)
{
    if (!path || !path[0] || strlen(path) >= NP_MM_PATH_CAP) return false;
    for (const unsigned char *p = (const unsigned char *)path; *p; p++)
        if (*p < 32 || *p == '|' || *p == ';') return false;
    return true;
}

static void mm_name_of(const char *path, char *out, size_t cap)
{
    const char *base = path;
    for (const char *p = path; *p; p++)
        if (*p == '/' || *p == '\\') base = p + 1;
    size_t o = 0;
    for (; *base && o + 1 < cap; base++) {
        unsigned char c = (unsigned char)*base;
        if (c < 32 || c == '|' || c == ';') c = '_';
        out[o++] = (char)c;
    }
    out[o] = '\0';
}

bool np_mm_add_bytes(np_mm_list_t *ml, const char *path,
                     const void *data, size_t len)
{
    if (!ml || !mm_path_ok(path) || !data || len == 0 ||
        len > NP_MM_FILE_MAX || ml->n >= NP_MM_MAX)
        return false;
    for (int i = 0; i < ml->n; i++)
        if (strcmp(ml->it[i].path, path) == 0) return false;  /* 同源去重 */

    long w = 0, h = 0;
    unsigned char head[64];
    size_t hn = len < sizeof head ? len : sizeof head;
    memcpy(head, data, hn);
    int fmt = np_mm_detect(head, hn, &w, &h);
    if (!fmt) return false;

    np_mm_item_t *it = &ml->it[ml->n++];
    memset(it, 0, sizeof *it);
    snprintf(it->path, sizeof it->path, "%s", path);
    mm_name_of(path, it->name, sizeof it->name);
    it->fmt = fmt;
    it->w = w;
    it->h = h;
    it->len = (long)len;
    unsigned char dg[32];
    np_sha256(data, len, dg);
    for (int i = 0; i < 8; i++)
        snprintf(it->hash16 + i * 2, 3, "%02x", dg[i]);
    return true;
}

bool np_mm_add_file(np_mm_list_t *ml, const char *path)
{
    if (!ml || !mm_path_ok(path) || ml->n >= NP_MM_MAX) return false;
    for (int i = 0; i < ml->n; i++)
        if (strcmp(ml->it[i].path, path) == 0) return false;

    /* 多读 1 字节用于识别超限；12MB+1 缓冲在堆上，不落栈。 */
    unsigned char *buf = (unsigned char *)malloc(NP_MM_FILE_MAX + 1);
    if (!buf) return false;
    FILE *f = mm_fopen(path, "rb");
    if (!f) { free(buf); return false; }
    size_t got = fread(buf, 1, NP_MM_FILE_MAX + 1, f);
    bool bad = ferror(f) != 0;
    fclose(f);
    if (bad || got == 0 || got > NP_MM_FILE_MAX) { free(buf); return false; }
    bool ok = np_mm_add_bytes(ml, path, buf, got);
    free(buf);
    return ok;
}

bool np_mm_remove(np_mm_list_t *ml, int idx)
{
    if (!ml || idx < 0 || idx >= ml->n) return false;
    if (idx < ml->n - 1)
        memmove(&ml->it[idx], &ml->it[idx + 1],
                sizeof(np_mm_item_t) * (size_t)(ml->n - 1 - idx));
    ml->n--;
    memset(&ml->it[ml->n], 0, sizeof(np_mm_item_t));
    return true;
}

/* ---------------- 上下文卡 ---------------- */

static bool mm_append(char *out, size_t cap, size_t *pos,
                      const char *fmt, ...)
{
    if (*pos >= cap) return false;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(out + *pos, cap - *pos, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= cap - *pos) return false;  /* 截断即拒绝 */
    *pos += (size_t)n;
    return true;
}

bool np_mm_render_card(const np_mm_list_t *ml, const char *note,
                       char *out, size_t cap)
{
    if (!ml || !out || cap < 64) return false;
    size_t pos = 0;
    out[0] = '\0';
    if (!mm_append(out, cap, &pos,
                   "多模态上下文卡（D1 探索 · 候选·待确认）\n"
                   "备注：%s\n图像附件：%d/%d\n",
                   note && note[0] ? note : "（无）", ml->n, NP_MM_MAX))
        return false;
    for (int i = 0; i < ml->n; i++) {
        const np_mm_item_t *it = &ml->it[i];
        if (!mm_append(out, cap, &pos,
                       "%d) %s [%s] %ldx%ld · %ld bytes · SHA256:%s…\n"
                       "   来源：%s\n",
                       i + 1, it->name, np_mm_format_name(it->fmt),
                       it->w, it->h, it->len, it->hash16, it->path))
            return false;
    }
    return mm_append(out, cap, &pos,
                     "边界：仅打包元数据与来源；图像语义理解/OCR 未实现，"
                     "需支持视觉的后端在转正后消费。");
}

/* ---------------- 持久化 ---------------- */

static bool mm_pack(const np_mm_item_t *it, char *out, size_t cap)
{
    int n = snprintf(out, cap, "%s|%s|%d|%ld|%ld|%ld|%s",
                     it->path, it->name, it->fmt, it->w, it->h, it->len,
                     it->hash16[0] ? it->hash16 : "-");
    return n >= 0 && (size_t)n < cap;
}

bool np_mm_save(const np_mm_list_t *ml, char *out, size_t cap)
{
    if (!ml || !out || cap == 0) return false;
    out[0] = '\0';
    size_t pos = 0;
    for (int i = 0; i < ml->n; i++) {
        char seg[NP_MM_SER_CAP];
        if (!mm_pack(&ml->it[i], seg, sizeof seg)) return false;
        size_t len = strlen(seg);
        if (pos + len + 2 >= cap) return false;    /* 整体拒绝，不截断 */
        if (pos) out[pos++] = ';';
        memcpy(out + pos, seg, len + 1);
        pos += len;
    }
    return true;
}

static bool mm_parse_long(const char *s, long *out, bool positive)
{
    if (!s || !s[0]) return false;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (!end || *end != '\0') return false;
    if (positive && v <= 0) return false;
    *out = v;
    return true;
}

bool np_mm_load(np_mm_list_t *ml, const char *s)
{
    if (!ml || !s) return false;
    np_mm_list_t tmp;
    np_mm_init(&tmp);
    if (!s[0]) { *ml = tmp; return true; }

    char buf[NP_MM_SAVE_CAP];
    if (strlen(s) >= sizeof buf) return false;
    memcpy(buf, s, strlen(s) + 1);

    char *p = buf;
    while (p) {
        char *seg = p;
        char *next = strchr(p, ';');
        if (next) { *next = '\0'; next++; }

        char *f[7];
        int nf = 0;
        char *fp = seg;
        for (;;) {
            if (nf >= 7) return false;
            f[nf++] = fp;
            char *bar = strchr(fp, '|');
            if (!bar) break;
            *bar = '\0';
            fp = bar + 1;
        }
        if (nf != 7) return false;
        if (!f[0][0] || !f[1][0] || strlen(f[0]) >= NP_MM_PATH_CAP ||
            strlen(f[1]) >= NP_MM_NAME_CAP)
            return false;
        if (!mm_path_ok(f[0])) return false;      /* 含 '|' ';' 控制字符 → 拒 */
        long fmt, w, h, len;
        if (!mm_parse_long(f[2], &fmt, false)) return false;
        if (fmt < NP_MM_FMT_PNG || fmt > NP_MM_FMT_WEBP) return false;
        if (!mm_parse_long(f[3], &w, true) || w > NP_MM_DIM_MAX) return false;
        if (!mm_parse_long(f[4], &h, true) || h > NP_MM_DIM_MAX) return false;
        if (!mm_parse_long(f[5], &len, true) ||
            len > NP_MM_FILE_MAX) return false;
        if (strcmp(f[6], "-") != 0) {
            if (strlen(f[6]) != 16) return false;
            for (size_t k = 0; k < 16; k++) {
                unsigned char c = (unsigned char)f[6][k];
                bool hex = (c >= '0' && c <= '9') ||
                           (c >= 'a' && c <= 'f') ||
                           (c >= 'A' && c <= 'F');
                if (!hex) return false;
            }
        }
        if (tmp.n >= NP_MM_MAX) return false;     /* 超量整体拒绝 */

        np_mm_item_t *it = &tmp.it[tmp.n++];
        memset(it, 0, sizeof *it);
        snprintf(it->path, sizeof it->path, "%s", f[0]);
        snprintf(it->name, sizeof it->name, "%s", f[1]);
        it->fmt = (int)fmt;
        it->w = w;
        it->h = h;
        it->len = len;
        if (strcmp(f[6], "-") != 0)
            snprintf(it->hash16, sizeof it->hash16, "%s", f[6]);
        p = next;
    }
    *ml = tmp;
    return true;
}
