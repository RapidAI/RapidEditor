/* test_mmv.c — D1 多模态视觉后端联调单测。
 * 覆盖：注入式解码成功/指纹漂移/头部不一致/像素放大上限/解码失败/尺寸不符/
 * 结果零泄漏/卡缓冲不足/控制字符压平/真实 stb 解码 golden PNG/WebP 降级/
 * 小图 cell 钳制/参数守卫。runIn = repo。
 */
#include "np_mmv.h"
#include "np_mmv_backend.h"

#include <limits.h>
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#define MKDIR(d) _mkdir(d)
#define RMDIR(d) _rmdir(d)
#else
#include <sys/stat.h>
#define MKDIR(d) mkdir(d, 0777)
#define RMDIR(d) rmdir(d)
#endif

static int checks = 0, fails = 0;
#define CHECK(x) do { ++checks; if (!(x)) { \
    printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); ++fails; } } while (0)

#define TMPDIR "_tmmv_tmp"

static FILE *tv_fopen(const char *path, const char *mode)
{
    FILE *f = NULL;
#ifdef _WIN32
    if (fopen_s(&f, path, mode) != 0) return NULL;
#else
    f = fopen(path, mode);
#endif
    return f;
}

static void put_be32(unsigned char *p, unsigned v)
{
    p[0] = (unsigned char)(v >> 24); p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);  p[3] = (unsigned char)v;
}

/* 足以通过 np_mm_detect 的 PNG 头；fake 解码器不读 IDAT。 */
static void fake_png(unsigned char *b, int w, int h)
{
    memset(b, 0, 48);
    memcpy(b, "\x89PNG\r\n\x1a\n", 8);
    put_be32(b + 8, 13);
    memcpy(b + 12, "IHDR", 4);
    put_be32(b + 16, (unsigned)w);
    put_be32(b + 20, (unsigned)h);
    b[24] = 8; b[25] = 2;
}

static bool write_file(const char *path, const unsigned char *b, size_t n)
{
    FILE *f = tv_fopen(path, "wb");
    if (!f) return false;
    if (fwrite(b, 1, n, f) != n) { fclose(f); return false; }
    return fclose(f) == 0;
}

static int dec_calls = 0;

static bool fake_gradient(const unsigned char *bytes, size_t len,
                          int w, int h, unsigned char *rgba, size_t cap,
                          int *ow, int *oh, void *user)
{
    (void)bytes; (void)len; (void)user;
    dec_calls++;
    if (!rgba || cap < (size_t)w * (size_t)h * 4u) return false;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            size_t p = ((size_t)y * (size_t)w + (size_t)x) * 4u;
            rgba[p]     = (unsigned char)((w > 1) ? x * 255 / (w - 1) : 0);
            rgba[p + 1] = (unsigned char)((h > 1) ? y * 255 / (h - 1) : 0);
            rgba[p + 2] = 0;
            rgba[p + 3] = 255;
        }
    }
    *ow = w; *oh = h;
    return true;
}

static bool fake_fail(const unsigned char *b, size_t n, int w, int h,
                      unsigned char *r, size_t c, int *ow, int *oh, void *u)
{
    (void)b; (void)n; (void)w; (void)h; (void)r; (void)c; (void)ow; (void)oh; (void)u;
    dec_calls++;
    return false;
}

static bool fake_wrong_dims(const unsigned char *b, size_t n, int w, int h,
                            unsigned char *r, size_t c, int *ow, int *oh, void *u)
{
    (void)b; (void)n; (void)r; (void)c; (void)u;
    dec_calls++;
    *ow = w + 1; *oh = h;
    return true;
}

static void zero_out_check(const np_mmv_result_t *r)
{
    unsigned char zero[8192];
    memset(zero, 0, sizeof zero);
    CHECK(memcmp(r->path, zero, sizeof r->path) == 0);
    CHECK(memcmp(r->sig, zero, sizeof r->sig) == 0);
    CHECK(memcmp(r->card, zero, sizeof r->card) == 0);
    CHECK(r->w == 0 && r->h == 0 && r->lum[0] == 0);
}

static void test_status_names(void)
{
    np_mmv_status_t all[] = {
        NP_MMV_OK, NP_MMV_ERR_ARG, NP_MMV_ERR_READ, NP_MMV_ERR_FP,
        NP_MMV_ERR_HEADER, NP_MMV_ERR_TOO_LARGE, NP_MMV_ERR_DECODE,
        NP_MMV_ERR_DIMS, NP_MMV_ERR_CARD
    };
    for (unsigned i = 0; i < sizeof all / sizeof all[0]; i++) {
        const char *s = np_mmv_status_name(all[i]);
        CHECK(s && s[0]);
    }
    CHECK(strcmp(np_mmv_status_name(NP_MMV_ERR_FP), "指纹不一致") == 0);
    CHECK(strcmp(np_mmv_status_name((np_mmv_status_t)999), "未知状态") == 0);
}

static void test_gradient_success(void)
{
    unsigned char b[48];
    np_mm_list_t ml;
    np_mmv_result_t r;
    fake_png(b, 8, 8);
    CHECK(write_file(TMPDIR "/g.png", b, sizeof b));
    np_mm_init(&ml);
    CHECK(np_mm_add_bytes(&ml, TMPDIR "/g.png", b, sizeof b));

    dec_calls = 0;
    CHECK(np_mmv_analyze_file(&ml, 0, fake_gradient, NULL, &r));
    CHECK(r.status == NP_MMV_OK);
    CHECK(dec_calls == 1);
    CHECK(r.w == 8 && r.h == 8 && r.fmt == NP_MM_FMT_PNG);
    CHECK(strcmp(r.path, TMPDIR "/g.png") == 0);
    CHECK(r.lum[0] < 40 && r.lum[NP_MMV_CELLS - 1] > 180);
    CHECK(r.dark > 0 && r.light > 0);
    CHECK(r.saturated >= 0 && r.saturated <= NP_MMV_CELLS);
    CHECK(r.avg[0] > 0 && r.avg[1] > 0 && r.avg[2] == 0);
    CHECK(strlen(r.sig) == NP_MMV_GRID * (NP_MMV_GRID + 1) - 1);
    CHECK(r.sig[NP_MMV_GRID] == '\n');
    CHECK(strstr(r.card, "非语义理解") != NULL);
    CHECK(strstr(r.card, "亮度网格 8x8") != NULL);
    CHECK(strstr(r.card, "SHA-256") != NULL);

    /* 卡缓冲不足 → false，不写半截 */
    char small[32];
    memcpy(small, "KEEP", 5);
    CHECK(!np_mmv_render_card(&r, "备注", small, sizeof small));
    CHECK(strcmp(small, "KEEP") == 0);
    CHECK(!np_mmv_render_card(NULL, "x", small, sizeof small));
    char big[NP_MMV_CARD_CAP];
    CHECK(np_mmv_render_card(&r, "line1\nline2\tx", big, sizeof big));
    CHECK(strstr(big, "line1 line2 x") != NULL);
}

static void test_gates(void)
{
    unsigned char b[48];
    np_mm_list_t ml;
    np_mmv_result_t r;
    unsigned char extra = 0x7e;
    FILE *f;

    /* 指纹漂移：清单记下后文件被改动 */
    fake_png(b, 8, 8);
    CHECK(write_file(TMPDIR "/drift.png", b, sizeof b));
    np_mm_init(&ml);
    CHECK(np_mm_add_bytes(&ml, TMPDIR "/drift.png", b, sizeof b));
    f = tv_fopen(TMPDIR "/drift.png", "ab");
    CHECK(f != NULL);
    if (f) { fwrite(&extra, 1, 1, f); fclose(f); }
    dec_calls = 0;
    CHECK(!np_mmv_analyze_file(&ml, 0, fake_gradient, NULL, &r));
    CHECK(r.status == NP_MMV_ERR_FP);
    CHECK(dec_calls == 0);
    zero_out_check(&r);

    /* 头部与清单不一致 */
    fake_png(b, 8, 8);
    CHECK(write_file(TMPDIR "/head.png", b, sizeof b));
    np_mm_init(&ml);
    CHECK(np_mm_add_bytes(&ml, TMPDIR "/head.png", b, sizeof b));
    ml.it[0].h = 9;
    CHECK(!np_mmv_analyze_file(&ml, 0, fake_gradient, NULL, &r));
    CHECK(r.status == NP_MMV_ERR_HEADER);
    zero_out_check(&r);

    /* 像素放大上限：头声称 5000x5000（25MP），不得调用后端 */
    fake_png(b, 5000, 5000);
    CHECK(write_file(TMPDIR "/huge.png", b, sizeof b));
    np_mm_init(&ml);
    CHECK(np_mm_add_bytes(&ml, TMPDIR "/huge.png", b, sizeof b));
    dec_calls = 0;
    CHECK(!np_mmv_analyze_file(&ml, 0, fake_gradient, NULL, &r));
    CHECK(r.status == NP_MMV_ERR_TOO_LARGE);
    CHECK(dec_calls == 0);
    zero_out_check(&r);

    /* 解码失败 / 尺寸不一致 */
    fake_png(b, 8, 8);
    CHECK(write_file(TMPDIR "/fail.png", b, sizeof b));
    np_mm_init(&ml);
    CHECK(np_mm_add_bytes(&ml, TMPDIR "/fail.png", b, sizeof b));
    CHECK(!np_mmv_analyze_file(&ml, 0, fake_fail, NULL, &r));
    CHECK(r.status == NP_MMV_ERR_DECODE);
    zero_out_check(&r);
    CHECK(!np_mmv_analyze_file(&ml, 0, fake_wrong_dims, NULL, &r));
    CHECK(r.status == NP_MMV_ERR_DIMS);
    zero_out_check(&r);

    /* 小图（4x4）cell 钳制不得越界 */
    fake_png(b, 4, 4);
    CHECK(write_file(TMPDIR "/tiny.png", b, sizeof b));
    np_mm_init(&ml);
    CHECK(np_mm_add_bytes(&ml, TMPDIR "/tiny.png", b, sizeof b));
    CHECK(np_mmv_analyze_file(&ml, 0, fake_gradient, NULL, &r));
    CHECK(r.status == NP_MMV_OK && r.w == 4 && r.h == 4);
    CHECK(r.lum[NP_MMV_CELLS - 1] > 0);

    /* 参数守卫 */
    fake_png(b, 8, 8);
    CHECK(!np_mmv_analyze_file(NULL, 0, fake_gradient, NULL, &r));
    CHECK(r.status == NP_MMV_ERR_ARG);
    CHECK(!np_mmv_analyze_file(&ml, 1, fake_gradient, NULL, &r));
    CHECK(!np_mmv_analyze_file(&ml, 0, NULL, NULL, &r));
    CHECK(!np_mmv_analyze_file(&ml, 0, fake_gradient, NULL, NULL));
    CHECK(np_mmv_analyze_file(&ml, 0, fake_gradient, NULL, &r));
    CHECK(r.status == NP_MMV_OK);
}

static void test_stb_backend(void)
{
    np_mm_list_t ml;
    np_mmv_result_t r;
    unsigned char small_rgba[16];
    int ow = 0, oh = 0;
    unsigned char webp[32];
    FILE *f = tv_fopen("tests/golden/golden_mm.png", "rb");
    unsigned char png[256];
    size_t n = 0;

    CHECK(f != NULL);
    if (!f) return;
    n = fread(png, 1, sizeof png, f);
    fclose(f);
    CHECK(n > 24 && n < sizeof png);

    np_mm_init(&ml);
    CHECK(np_mm_add_file(&ml, "tests/golden/golden_mm.png"));
    CHECK(ml.n == 1 && ml.it[0].w == 16 && ml.it[0].h == 16);
    CHECK(np_mmv_analyze_file(&ml, 0, np_mmv_stb_decode, NULL, &r));
    CHECK(r.status == NP_MMV_OK);
    CHECK(r.w == 16 && r.h == 16);
    CHECK(r.lum[0] < 32);                       /* 左上黑 */
    CHECK(r.lum[7] > 200);                      /* 右上白 */
    CHECK(r.lum[56] > 20 && r.lum[56] < 120);   /* 左下暗红 */
    CHECK(r.saturated > 0);                     /* 红/绿象限高饱和 */
    CHECK(strstr(r.card, "16x16") != NULL);

    /* WebP 不在 stb 后端支持范围，明确失败 */
    memset(webp, 0, sizeof webp);
    memcpy(webp, "RIFF", 4);
    memcpy(webp + 8, "WEBP", 4);
    memcpy(webp + 12, "VP8 ", 4);
    webp[16] = 16; webp[17] = 0; webp[18] = 16; webp[19] = 0;
    CHECK(!np_mmv_stb_decode(webp, sizeof webp, 16, 16,
                             small_rgba, sizeof small_rgba, &ow, &oh, NULL));

    /* 后端自身参数守卫 */
    CHECK(!np_mmv_stb_decode(NULL, n, 16, 16, small_rgba,
                             sizeof small_rgba, &ow, &oh, NULL));
    CHECK(!np_mmv_stb_decode(png, n, 32, 16, small_rgba,
                             sizeof small_rgba, &ow, &oh, NULL));
    CHECK(!np_mmv_stb_decode(png, n, 16, 16, NULL,
                             sizeof small_rgba, &ow, &oh, NULL));
    CHECK(!np_mmv_stb_decode(png, n, 16, 16, small_rgba,
                             16, &ow, &oh, NULL));
    CHECK(!np_mmv_stb_decode(png, n, INT_MAX, 2, small_rgba,
                             sizeof small_rgba, &ow, &oh, NULL));
}

int main(void)
{
    MKDIR(TMPDIR);
    test_status_names();
    test_gradient_success();
    test_gates();
    test_stb_backend();
    remove(TMPDIR "/g.png");
    remove(TMPDIR "/drift.png");
    remove(TMPDIR "/head.png");
    remove(TMPDIR "/huge.png");
    remove(TMPDIR "/fail.png");
    remove(TMPDIR "/tiny.png");
    RMDIR(TMPDIR);
    printf("test_mmv: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
