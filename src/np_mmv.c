/* np_mmv.c — D1 多模态视觉后端联调核心。见 np_mmv.h。 */
#include "np_mmv.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "np_integrity.h"

#ifdef _WIN32
static FILE *mv_fopen(const char *path, const char *mode)
{
    FILE *fp = NULL;
    if (fopen_s(&fp, path, mode) != 0) return NULL;
    return fp;
}
#else
static FILE *mv_fopen(const char *path, const char *mode)
{
    return fopen(path, mode);
}
#endif

static void mv_zero(np_mmv_result_t *out, np_mmv_status_t st)
{
    if (!out) return;
    memset(out, 0, sizeof *out);
    out->status = st;
}

const char *np_mmv_status_name(np_mmv_status_t st)
{
    switch (st) {
    case NP_MMV_OK:           return "成功";
    case NP_MMV_ERR_ARG:      return "参数错误";
    case NP_MMV_ERR_READ:     return "文件读取失败";
    case NP_MMV_ERR_FP:       return "指纹不一致";
    case NP_MMV_ERR_HEADER:   return "头部与清单不一致";
    case NP_MMV_ERR_TOO_LARGE:return "像素数超限";
    case NP_MMV_ERR_DECODE:   return "后端解码失败";
    case NP_MMV_ERR_DIMS:     return "解码尺寸不一致";
    case NP_MMV_ERR_CARD:     return "上下文卡缓冲不足";
    default:                  return "未知状态";
    }
}

/* 大小写不敏感比较 SHA-256 前 16 hex（config 回读可能带大写）。 */
static bool mv_hex16_eq(const char *full_hex, const char *stored)
{
    if (!full_hex || !stored || strlen(stored) != 16) return false;
    for (int i = 0; i < 16; i++) {
        char a = full_hex[i], b = stored[i];
        if (a >= 'A' && a <= 'F') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'F') b = (char)(b - 'A' + 'a');
        if (a < '0' || a > 'f' || b < '0' || b > 'f') return false;
        if (a != b) return false;
    }
    return true;
}

/* 只读读回整张图像；长度由 ftell 决定，12MB 之外的文件直接拒绝。 */
static np_mmv_status_t mv_read_file(const char *path,
                                    unsigned char **bytes, size_t *len)
{
    FILE *fp = mv_fopen(path, "rb");
    if (!fp) return NP_MMV_ERR_READ;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NP_MMV_ERR_READ; }
    long n = ftell(fp);
    if (n <= 0 || n > NP_MM_FILE_MAX || fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return NP_MMV_ERR_READ;
    }
    unsigned char *buf = (unsigned char *)malloc((size_t)n);
    if (!buf) { fclose(fp); return NP_MMV_ERR_READ; }
    if (fread(buf, 1, (size_t)n, fp) != (size_t)n) {
        free(buf); fclose(fp); return NP_MMV_ERR_READ;
    }
    fclose(fp);
    *bytes = buf;
    *len = (size_t)n;
    return NP_MMV_OK;
}

/* 把 RGBA 压成 8x8 亮度网格；cell 内取所有像素平均值，避免采样偏差。 */
static void mv_signature(const unsigned char *rgba, int w, int h,
                         np_mmv_result_t *r)
{
    static const char ramp[] = " .:-=+*#%@";
    unsigned long ar = 0, ag = 0, ab = 0;
    size_t p = 0;

    for (int cy = 0; cy < NP_MMV_GRID; cy++) {
        int y0 = cy * h / NP_MMV_GRID;
        int y1 = (cy + 1) * h / NP_MMV_GRID;
        if (y1 > h) y1 = h;
        if (y1 <= y0) { y0 = y1 - 1; if (y0 < 0) y0 = 0; }
        for (int cx = 0; cx < NP_MMV_GRID; cx++) {
            int x0 = cx * w / NP_MMV_GRID;
            int x1 = (cx + 1) * w / NP_MMV_GRID;
            if (x1 > w) x1 = w;
            if (x1 <= x0) { x0 = x1 - 1; if (x0 < 0) x0 = 0; }
            unsigned long sr = 0, sg = 0, sb = 0;
            unsigned long cnt = 0;
            for (int y = y0; y < y1; y++) {
                for (int x = x0; x < x1; x++) {
                    p = ((size_t)y * (size_t)w + (size_t)x) * 4u;
                    sr += rgba[p]; sg += rgba[p + 1]; sb += rgba[p + 2];
                    cnt++;
                }
            }
            if (!cnt) cnt = 1;
            unsigned char cr = (unsigned char)(sr / cnt);
            unsigned char cg = (unsigned char)(sg / cnt);
            unsigned char cb = (unsigned char)(sb / cnt);
            ar += cr; ag += cg; ab += cb;
            unsigned lum = ((unsigned)cr * 77u + (unsigned)cg * 150u +
                            (unsigned)cb * 29u) >> 8;
            if (lum > 255u) lum = 255u;
            r->lum[cy * NP_MMV_GRID + cx] = (unsigned char)lum;
            if (lum < 64u) r->dark++;
            if (lum > 192u) r->light++;
            unsigned mx = cr, mn = cr;
            if (cg > mx) mx = cg; if (cg < mn) mn = cg;
            if (cb > mx) mx = cb; if (cb < mn) mn = cb;
            if (mx - mn > 64u) r->saturated++;
        }
    }
    r->avg[0] = (unsigned char)(ar / NP_MMV_CELLS);
    r->avg[1] = (unsigned char)(ag / NP_MMV_CELLS);
    r->avg[2] = (unsigned char)(ab / NP_MMV_CELLS);

    p = 0;
    for (int cy = 0; cy < NP_MMV_GRID; cy++) {
        for (int cx = 0; cx < NP_MMV_GRID; cx++) {
            unsigned v = r->lum[cy * NP_MMV_GRID + cx];
            r->sig[p++] = ramp[(v * 9u) / 255u];
        }
        if (cy + 1 < NP_MMV_GRID) r->sig[p++] = '\n';
    }
    r->sig[p] = '\0';
}

static void mv_flatten(const char *src, char *dst, size_t cap)
{
    size_t j = 0;
    if (!src || !cap) return;
    for (size_t i = 0; src[i] && j + 1 < cap; i++) {
        unsigned char c = (unsigned char)src[i];
        dst[j++] = (c < 0x20 || c == 0x7f) ? ' ' : (char)c;
    }
    dst[j] = '\0';
}

bool np_mmv_render_card(const np_mmv_result_t *r, const char *note,
                        char *out, size_t cap)
{
    char tmp[NP_MMV_CARD_CAP], nbuf[512];
    size_t used = 0;
    if (!r || r->status != NP_MMV_OK || !out || cap < 64) return false;
    mv_flatten(note ? note : "", nbuf, sizeof nbuf);

#define MV_APP(...) do {                                                      \
        int n_ = snprintf(tmp + used, sizeof tmp - used, __VA_ARGS__);        \
        if (n_ < 0 || (size_t)n_ >= sizeof tmp - used) return false;          \
        used += (size_t)n_;                                                   \
    } while (0)

    MV_APP("多模态视觉上下文（D1 · 启发式像素摘要，非语义理解/OCR）\n");
    MV_APP("备注：%s\n", nbuf);
    MV_APP("来源：%s（%s）\n", r->path, r->name);
    MV_APP("图像：%s · %dx%d · %ld bytes · SHA-256 %s…\n",
           np_mm_format_name(r->fmt), r->w, r->h, r->len, r->hash16);
    MV_APP("亮度网格 8x8（暗 → 亮）：\n%s\n", r->sig);
    MV_APP("平均 RGB：(%u,%u,%u) · 暗格 %d · 亮格 %d · 高饱和格 %d\n",
           (unsigned)r->avg[0], (unsigned)r->avg[1], (unsigned)r->avg[2],
           r->dark, r->light, r->saturated);
    MV_APP("边界：仅描述像素亮度/色彩分布，不代表图像语义；"
           "由支持视觉的后端自行判断。\n");
#undef MV_APP

    if (used + 1 > cap) return false;
    memcpy(out, tmp, used + 1);
    return true;
}

bool np_mmv_analyze_file(const np_mm_list_t *ml, int idx,
                         np_mmv_decode_fn dec, void *user,
                         np_mmv_result_t *out)
{
    unsigned char *bytes = NULL, *rgba = NULL;
    size_t len = 0, rgba_cap = 0;
    np_mmv_status_t st;
    long hw = 0, hh = 0;
    int ow = 0, oh = 0;
    char hex[65], note[96];

    if (!out) return false;
    mv_zero(out, NP_MMV_ERR_ARG);
    if (!ml || !dec || idx < 0 || idx >= ml->n) return false;
    const np_mm_item_t *it = &ml->it[idx];
    if (it->fmt <= 0 || !it->path[0] || it->w <= 0 || it->h <= 0) return false;

    st = mv_read_file(it->path, &bytes, &len);
    if (st != NP_MMV_OK) { mv_zero(out, st); return false; }

    unsigned char dg[32];
    np_sha256(bytes, len, dg);
    np_sha256_hex(dg, hex);
    if (!mv_hex16_eq(hex, it->hash16)) {
        free(bytes); mv_zero(out, NP_MMV_ERR_FP); return false;
    }

    if (np_mm_detect(bytes, len, &hw, &hh) != it->fmt ||
        hw != it->w || hh != it->h) {
        free(bytes); mv_zero(out, NP_MMV_ERR_HEADER); return false;
    }

    if ((size_t)it->h > NP_MMV_PIXEL_MAX / (size_t)it->w) {
        free(bytes); mv_zero(out, NP_MMV_ERR_TOO_LARGE); return false;
    }
    rgba_cap = (size_t)it->w * (size_t)it->h * 4u;
    rgba = (unsigned char *)malloc(rgba_cap);
    if (!rgba) { free(bytes); mv_zero(out, NP_MMV_ERR_READ); return false; }
    memset(rgba, 0, rgba_cap);

    if (!dec(bytes, len, (int)it->w, (int)it->h,
             rgba, rgba_cap, &ow, &oh, user)) {
        free(rgba); free(bytes); mv_zero(out, NP_MMV_ERR_DECODE); return false;
    }
    if (ow != it->w || oh != it->h) {
        free(rgba); free(bytes); mv_zero(out, NP_MMV_ERR_DIMS); return false;
    }
    free(bytes);

    out->status = NP_MMV_OK;
    snprintf(out->path, sizeof out->path, "%s", it->path);
    snprintf(out->name, sizeof out->name, "%s", it->name);
    snprintf(out->hash16, sizeof out->hash16, "%s", it->hash16);
    out->fmt = it->fmt;
    out->w = (int)it->w; out->h = (int)it->h; out->len = it->len;
    mv_signature(rgba, out->w, out->h, out);
    free(rgba);

    snprintf(note, sizeof note, "尺寸 %dx%d，指纹 %s…", out->w, out->h,
             out->hash16);
    if (!np_mmv_render_card(out, note, out->card, sizeof out->card)) {
        mv_zero(out, NP_MMV_ERR_CARD);
        return false;
    }
    return true;
}
