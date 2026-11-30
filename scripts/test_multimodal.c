/* test_multimodal.c — D1 多模态基础层单测。
 * 覆盖：5 种图像格式魔数+宽高解析（含 JPEG SOF 扫描 / WebP 三变体）/
 * 截断与伪造头 fail-closed/真实临时文件读取与超限拒绝/清单增删去重/
 * 单行清单 roundtrip + 损坏输入整体拒绝/上下文卡渲染与截断保护。
 * runIn = repo（临时目录写测试文件，测后清理）。
 */
#include "np_multimodal.h"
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

#define TMPDIR "_td1mm_tmp"

static FILE *tm_fopen(const char *path, const char *mode)
{
    FILE *f = NULL;
#ifdef _WIN32
    if (fopen_s(&f, path, mode) != 0) return NULL;
#else
    f = fopen(path, mode);
#endif
    return f;
}

static void put_be16(unsigned char *p, unsigned v) { p[0]=(unsigned char)(v>>8); p[1]=(unsigned char)v; }
static void put_le16(unsigned char *p, unsigned v) { p[0]=(unsigned char)v; p[1]=(unsigned char)(v>>8); }
static void put_be32(unsigned char *p, unsigned v) { p[0]=(unsigned char)(v>>24); p[1]=(unsigned char)(v>>16); p[2]=(unsigned char)(v>>8); p[3]=(unsigned char)v; }
static void put_le32(unsigned char *p, unsigned v) { p[0]=(unsigned char)v; p[1]=(unsigned char)(v>>8); p[2]=(unsigned char)(v>>16); p[3]=(unsigned char)(v>>24); }

/* ------------------------------------------------- 头部识别 -- */
static void test_detect(void)
{
    long w = 0, h = 0;
    unsigned char b[128];

    /* PNG 32x16 */
    memset(b, 0, sizeof b);
    memcpy(b, "\x89PNG\r\n\x1a\n", 8);
    put_be32(b + 8, 13);
    memcpy(b + 12, "IHDR", 4);
    put_be32(b + 16, 32);
    put_be32(b + 20, 16);
    CHECK(np_mm_detect(b, sizeof b, &w, &h) == NP_MM_FMT_PNG);
    CHECK(w == 32 && h == 16);
    CHECK(np_mm_detect(b, 20, &w, &h) == 0);      /* 截断：IHDR 宽高未齐 */
    b[12] = 'X';
    CHECK(np_mm_detect(b, sizeof b, &w, &h) == 0);/* 非 IHDR → 拒绝 */
    memcpy(b + 12, "IHDR", 4);

    /* JPEG：APP0 跳过 + SOF0（宽 17 高 9） */
    memset(b, 0, sizeof b);
    b[0] = 0xFF; b[1] = 0xD8;
    b[2] = 0xFF; b[3] = 0xE0; put_be16(b + 4, 16);
    b[22] = 0xFF; b[23] = 0xC0; put_be16(b + 24, 17);
    b[26] = 8; put_be16(b + 27, 9); put_be16(b + 29, 17);
    b[31] = 3;
    CHECK(np_mm_detect(b, sizeof b, &w, &h) == NP_MM_FMT_JPEG);
    CHECK(w == 17 && h == 9);
    CHECK(np_mm_detect(b, 30, &w, &h) == 0);      /* SOF 被截断 → 拒绝 */
    /* DHT(0xC4) 不是 SOF，应跳过；只有 SOS 无 SOF → 拒绝 */
    b[23] = 0xC4;
    CHECK(np_mm_detect(b, sizeof b, &w, &h) == 0);
    b[23] = 0xC0;
    /* 孤立 SOI/无 SOF */
    CHECK(np_mm_detect(b, 4, &w, &h) == 0);

    /* GIF89a 11x22 */
    memset(b, 0, sizeof b);
    memcpy(b, "GIF89a", 6);
    put_le16(b + 6, 11); put_le16(b + 8, 22);
    CHECK(np_mm_detect(b, sizeof b, &w, &h) == NP_MM_FMT_GIF);
    CHECK(w == 11 && h == 22);
    b[4] = '7';   /* GIF87a 同样合法 */
    CHECK(np_mm_detect(b, sizeof b, &w, &h) == NP_MM_FMT_GIF);
    b[4] = 'X';
    CHECK(np_mm_detect(b, sizeof b, &w, &h) == 0);

    /* BMP：BITMAPINFOHEADER 40，宽 64，高 -48（自底向上，取绝对值） */
    memset(b, 0, sizeof b);
    b[0] = 'B'; b[1] = 'M';
    put_le32(b + 14, 40);
    put_le32(b + 18, 64);
    put_le32(b + 22, (unsigned)-48);
    CHECK(np_mm_detect(b, sizeof b, &w, &h) == NP_MM_FMT_BMP);
    CHECK(w == 64 && h == 48);
    /* COREHEADER 12，宽高 16 位 */
    memset(b, 0, sizeof b);
    b[0] = 'B'; b[1] = 'M';
    put_le32(b + 14, 12);
    put_le16(b + 18, 7); put_le16(b + 20, 3);
    CHECK(np_mm_detect(b, sizeof b, &w, &h) == NP_MM_FMT_BMP);
    CHECK(w == 7 && h == 3);
    /* 未知 DIB 头 → 拒绝 */
    b[14] = 99;
    CHECK(np_mm_detect(b, sizeof b, &w, &h) == 0);

    /* WebP VP8X：宽 101 高 51（存 w-1/h-1 的 24 位 LE） */
    memset(b, 0, sizeof b);
    memcpy(b, "RIFF", 4); memcpy(b + 8, "WEBP", 4);
    memcpy(b + 12, "VP8X", 4);
    b[24] = 100; b[27] = 50;
    CHECK(np_mm_detect(b, sizeof b, &w, &h) == NP_MM_FMT_WEBP);
    CHECK(w == 101 && h == 51);
    CHECK(np_mm_detect(b, 26, &w, &h) == 0);

    /* WebP VP8 lossy：同步码 + 14 位宽高（高位 0x4000 是扩展位） */
    memset(b, 0, sizeof b);
    memcpy(b, "RIFF", 4); memcpy(b + 8, "WEBP", 4);
    memcpy(b + 12, "VP8 ", 4);
    b[23] = 0x9d; b[24] = 0x01; b[25] = 0x2a;
    put_be16(b + 26, 0x4000u | 200);
    put_be16(b + 28, 0x4000u | 100);
    CHECK(np_mm_detect(b, sizeof b, &w, &h) == NP_MM_FMT_WEBP);
    CHECK(w == 200 && h == 100);
    b[23] = 0;   /* 同步码错 → 拒绝 */
    CHECK(np_mm_detect(b, sizeof b, &w, &h) == 0);

    /* WebP VP8L lossless：14 位打包宽高 */
    memset(b, 0, sizeof b);
    memcpy(b, "RIFF", 4); memcpy(b + 8, "WEBP", 4);
    memcpy(b + 12, "VP8L", 4);
    b[20] = 0x2f;
    b[21] = 0x63; b[22] = 0x40; b[23] = 0x0c; b[24] = 0;
    CHECK(np_mm_detect(b, sizeof b, &w, &h) == NP_MM_FMT_WEBP);
    CHECK(w == 100 && h == 50);
    b[20] = 0;
    CHECK(np_mm_detect(b, sizeof b, &w, &h) == 0);

    /* 伪造超大宽高 → 拒绝（fail-closed） */
    memset(b, 0, sizeof b);
    memcpy(b, "\x89PNG\r\n\x1a\n", 8);
    memcpy(b + 12, "IHDR", 4);
    put_be32(b + 16, 0x7FFFFFFFu);
    put_be32(b + 20, 16);
    CHECK(np_mm_detect(b, sizeof b, &w, &h) == 0);
    put_be32(b + 16, 32); put_be32(b + 20, 0);
    CHECK(np_mm_detect(b, sizeof b, &w, &h) == 0);

    /* 非法参数 */
    CHECK(np_mm_detect(NULL, 64, &w, &h) == 0);
    CHECK(np_mm_detect(b, 2, &w, &h) == 0);
    CHECK(np_mm_detect(b, sizeof b, NULL, &h) == 0);
    CHECK(np_mm_detect(b, sizeof b, &w, NULL) == 0);
    CHECK(strcmp(np_mm_format_name(NP_MM_FMT_PNG), "PNG") == 0);
    CHECK(strcmp(np_mm_format_name(NP_MM_FMT_WEBP), "WebP") == 0);
    CHECK(strcmp(np_mm_format_name(0), "未知") == 0);
}

/* ------------------------------------------------- 清单增删 -- */
static void test_list_bytes(void)
{
    np_mm_list_t ml;
    np_mm_init(&ml);
    CHECK(ml.n == 0);
    unsigned char png[64];
    memset(png, 0, sizeof png);
    memcpy(png, "\x89PNG\r\n\x1a\n", 8);
    memcpy(png + 12, "IHDR", 4);
    put_be32(png + 16, 32); put_be32(png + 20, 16);

    CHECK(np_mm_add_bytes(&ml, "dir/a.png", png, sizeof png));
    CHECK(ml.n == 1);
    CHECK(strcmp(ml.it[0].name, "a.png") == 0);
    CHECK(ml.it[0].fmt == NP_MM_FMT_PNG && ml.it[0].w == 32 && ml.it[0].h == 16);
    CHECK(ml.it[0].len == (long)sizeof png && strlen(ml.it[0].hash16) == 16);

    /* 去重：同路径拒绝；不同路径可加 */
    CHECK(!np_mm_add_bytes(&ml, "dir/a.png", png, sizeof png));
    CHECK(np_mm_add_bytes(&ml, "dir\\b.PNG", png, sizeof png));
    CHECK(ml.n == 2 && strcmp(ml.it[1].name, "b.PNG") == 0); /* 清单按加入顺序追加 */

    /* 参数非法 */
    CHECK(!np_mm_add_bytes(NULL, "x.png", png, sizeof png));
    CHECK(!np_mm_add_bytes(&ml, "", png, sizeof png));
    CHECK(!np_mm_add_bytes(&ml, "bad|pipe.png", png, sizeof png));
    CHECK(!np_mm_add_bytes(&ml, "bad;semi.png", png, sizeof png));
    CHECK(!np_mm_add_bytes(&ml, NULL, png, sizeof png));
    CHECK(!np_mm_add_bytes(&ml, "x.png", NULL, sizeof png));
    CHECK(!np_mm_add_bytes(&ml, "x.png", png, 0));
    CHECK(!np_mm_add_bytes(&ml, "x.png", png + 4, 8));       /* 不是图像头 */

    /* 满员拒绝 */
    for (int i = 2; i < NP_MM_MAX; i++) {
        char p[32];
        snprintf(p, sizeof p, "c%d.png", i);
        CHECK(np_mm_add_bytes(&ml, p, png, sizeof png));
    }
    CHECK(ml.n == NP_MM_MAX);
    CHECK(!np_mm_add_bytes(&ml, "overflow.png", png, sizeof png));
    CHECK(ml.n == NP_MM_MAX);

    /* 删除与索引校验 */
    CHECK(!np_mm_remove(&ml, -1));
    CHECK(!np_mm_remove(&ml, 999));
    CHECK(np_mm_remove(&ml, 0));
    CHECK(ml.n == NP_MM_MAX - 1);
    CHECK(np_mm_add_bytes(&ml, "fits.png", png, sizeof png));
    CHECK(ml.n == NP_MM_MAX);
}

/* ------------------------------------------------- 真实文件 -- */
static void test_file_io(void)
{
    MKDIR(TMPDIR);
    unsigned char png[64];
    memset(png, 0, sizeof png);
    memcpy(png, "\x89PNG\r\n\x1a\n", 8);
    memcpy(png + 12, "IHDR", 4);
    put_be32(png + 16, 8); put_be32(png + 20, 4);

    const char *path = TMPDIR "/sample.png";
    FILE *f = tm_fopen(path, "wb");
    CHECK(f != NULL);
    if (f) {
        CHECK(fwrite(png, 1, sizeof png, f) == sizeof png);
        fclose(f);
    }
    np_mm_list_t ml;
    np_mm_init(&ml);
    CHECK(np_mm_add_file(&ml, path));
    CHECK(ml.n == 1 && ml.it[0].w == 8 && ml.it[0].h == 4);
    CHECK(strcmp(ml.it[0].name, "sample.png") == 0);

    /* 不存在 / 不是图像 / 参数非法 */
    CHECK(!np_mm_add_file(&ml, TMPDIR "/missing.png"));
    CHECK(!np_mm_add_file(&ml, NULL));
    CHECK(!np_mm_add_file(&ml, ""));
    CHECK(!np_mm_add_file(NULL, path));
    const char *txt = TMPDIR "/not-image.png";
    f = tm_fopen(txt, "wb");
    CHECK(f != NULL);
    if (f) { fwrite("hello world", 1, 11, f); fclose(f); }
    CHECK(!np_mm_add_file(&ml, txt));

    /* 超限：造 12MB+1 的稀疏文件（头部为合法 PNG） */
    const char *big = TMPDIR "/oversize.png";
    f = tm_fopen(big, "wb");
    CHECK(f != NULL);
    if (f) {
        CHECK(fwrite(png, 1, sizeof png, f) == sizeof png);
        CHECK(fseek(f, NP_MM_FILE_MAX, SEEK_SET) == 0);
        CHECK(fputc('X', f) != EOF);
        fclose(f);
    }
    CHECK(!np_mm_add_file(&ml, big));
    CHECK(ml.n == 1);              /* 超限不污染清单 */

    (void)remove(path); (void)remove(txt); (void)remove(big);
    RMDIR(TMPDIR);
}

/* ------------------------------------------------- 持久化 -- */
static void test_save_load(void)
{
    np_mm_list_t ml;
    np_mm_init(&ml);
    unsigned char gif[32];
    memset(gif, 0, sizeof gif);
    memcpy(gif, "GIF89a", 6);
    put_le16(gif + 6, 13); put_le16(gif + 8, 7);
    CHECK(np_mm_add_bytes(&ml, "assets/pic.gif", gif, sizeof gif));

    char buf[NP_MM_SAVE_CAP];
    CHECK(np_mm_save(&ml, buf, sizeof buf));
    CHECK(!strstr(buf, "\n"));
    CHECK(strstr(buf, "assets/pic.gif|pic.gif|3|13|7|32|") != NULL);

    np_mm_list_t r2;
    CHECK(np_mm_load(&r2, buf));
    CHECK(r2.n == 1);
    CHECK(strcmp(r2.it[0].path, "assets/pic.gif") == 0);
    CHECK(r2.it[0].fmt == NP_MM_FMT_GIF && r2.it[0].w == 13 && r2.it[0].h == 7);
    CHECK(strcmp(r2.it[0].hash16, ml.it[0].hash16) == 0);

    /* 空清单 roundtrip */
    np_mm_list_t empty;
    np_mm_init(&empty);
    char ebuf[16];
    CHECK(np_mm_save(&empty, ebuf, sizeof ebuf) && ebuf[0] == '\0');
    CHECK(np_mm_load(&r2, ebuf) && r2.n == 0);

    /* 损坏输入整体拒绝 */
    CHECK(!np_mm_load(&r2, NULL));
    CHECK(!np_mm_load(NULL, buf));
    CHECK(!np_mm_load(&r2, "a|b|1|1|1|1"));                    /* 6 段 */
    CHECK(!np_mm_load(&r2, "a|b|1|1|1|1|-|extra"));           /* 8 段 */
    CHECK(!np_mm_load(&r2, "|b|1|1|1|1|-"));                  /* 空路径 */
    CHECK(!np_mm_load(&r2, "a||1|1|1|1|-"));                  /* 空名字 */
    CHECK(!np_mm_load(&r2, "a|b|0|1|1|1|-"));                 /* 未知格式 */
    CHECK(!np_mm_load(&r2, "a|b|9|1|1|1|-"));
    CHECK(!np_mm_load(&r2, "a|b|1|0|1|1|-"));                 /* 宽 0 */
    CHECK(!np_mm_load(&r2, "a|b|1|-1|1|1|-"));
    CHECK(!np_mm_load(&r2, "a|b|1|100001|1|1|-"));            /* 超宽 */
    CHECK(!np_mm_load(&r2, "a|b|1|1|0|1|-"));                 /* 高 0 */
    CHECK(!np_mm_load(&r2, "a|b|1|1|1|0|-"));                 /* 长度 0 */
    CHECK(!np_mm_load(&r2, "a|b|1|1|1|12582913|-"));          /* 超 12MB */
    CHECK(!np_mm_load(&r2, "a|b|1|1|1|1|notahexhash"));        /* 异常指纹 */
    CHECK(!np_mm_load(&r2, "a|b|x|1|1|1|-"));                 /* 非数字 */
    /* "-" 指纹合法 */
    CHECK(np_mm_load(&r2, "a|b|5|1|1|1|-"));
    CHECK(r2.n == 1 && r2.it[0].hash16[0] == '\0' && r2.it[0].fmt == NP_MM_FMT_WEBP);

    /* 超量整体拒绝：9 项 */
    {
        char big[NP_MM_SAVE_CAP];
        size_t pos = 0;
        big[0] = '\0';
        for (int i = 0; i < NP_MM_MAX + 1; i++) {
            char seg[128];
            int n = snprintf(seg, sizeof seg, "p%d|n%d|1|1|1|1|-", i, i);
            if (pos) big[pos++] = ';';
            memcpy(big + pos, seg, (size_t)n + 1);
            pos += (size_t)n;
        }
        CHECK(!np_mm_load(&r2, big));
    }
}

/* ------------------------------------------------- 上下文卡 -- */
static void test_card(void)
{
    np_mm_list_t ml;
    np_mm_init(&ml);
    unsigned char png[64];
    memset(png, 0, sizeof png);
    memcpy(png, "\x89PNG\r\n\x1a\n", 8);
    memcpy(png + 12, "IHDR", 4);
    put_be32(png + 16, 64); put_be32(png + 20, 48);
    CHECK(np_mm_add_bytes(&ml, "/tmp/a.png", png, sizeof png));
    CHECK(np_mm_add_bytes(&ml, "/tmp/b.png", png, sizeof png));

    char card[NP_MM_CARD_CAP];
    CHECK(np_mm_render_card(&ml, "请检查这两张截图", card, sizeof card));
    CHECK(strstr(card, "多模态上下文卡") != NULL);
    CHECK(strstr(card, "请检查这两张截图") != NULL);
    CHECK(strstr(card, "a.png [PNG] 64x48") != NULL);
    CHECK(strstr(card, "SHA256:") != NULL);
    CHECK(strstr(card, "来源：/tmp/a.png") != NULL);
    CHECK(strstr(card, "图像语义理解/OCR 未实现") != NULL);

    CHECK(np_mm_render_card(&ml, NULL, card, sizeof card));
    CHECK(strstr(card, "（无）") != NULL);
    /* 缓冲不足 → false，不输出半截卡 */
    CHECK(!np_mm_render_card(&ml, "x", card, 64));
    CHECK(!np_mm_render_card(NULL, "x", card, sizeof card));
    CHECK(!np_mm_render_card(&ml, "x", NULL, sizeof card));
    CHECK(!np_mm_render_card(&ml, "x", card, 8));
}

int main(void)
{
    test_detect();
    test_list_bytes();
    test_file_io();
    test_save_load();
    test_card();
    printf("multimodal: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
