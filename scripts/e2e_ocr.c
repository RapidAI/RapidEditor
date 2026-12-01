/* e2e_ocr.c — D1 本地 OCR 端到端：真实 rapidocrlite.dll + 打包模型。
 *
 * 前置（相对仓库根运行，或用参数指定）：
 *   - vendor/rapidocrlite/x64/rapidocrlite.dll
 *   - models/ocr/PP-OCRv6_det_small.onnx / PP-OCRv6_rec_small.onnx /
 *     PP-OCRv6_dict.txt
 *   - 一张含已知文本的 RGBA raw（fixture：tests/golden/ocr_e2e.rgba，
 *     320x120，"E2E OCR 你好 12345"）
 * 任何环境缺件时优雅 SKIP（exit 0），CI 无 vendor 时同样通过。
 * 产物（解包临时目录）落在 %TEMP%，不污染仓库。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "np_ocr.h"

static int g_fails = 0;
#define CHECK(cond, msg) do { if (cond) printf("  PASS %s\n", msg); \
    else { printf("  FAIL %s\n", msg); g_fails++; } } while (0)

static char g_root[MAX_PATH];

static int find_root(void)
{
    /* 优先 CWD（脚本一般从仓库根跑测试）；否则回退 exe 同目录树上找。 */
    DWORD n = GetCurrentDirectoryA(MAX_PATH, g_root);
    if (n == 0 || n >= MAX_PATH) return 0;
    char probe[MAX_PATH];
    snprintf(probe, sizeof probe, "%s\\vendor\\rapidocrlite\\x64\\rapidocrlite.dll",
             g_root);
    if (GetFileAttributesA(probe) != INVALID_FILE_ATTRIBUTES) return 1;
    /* exe 在 build/ 或 temp 下：向上最多 4 层找 vendor。 */
    char dir[MAX_PATH];
    UINT m = GetModuleFileNameA(NULL, dir, (DWORD)sizeof dir);
    if (m == 0 || m >= MAX_PATH) return 0;
    for (int i = 0; i < 4; i++) {
        char *slash = strrchr(dir, '\\');
        if (!slash) break;
        *slash = 0;
        snprintf(probe, sizeof probe,
                 "%s\\vendor\\rapidocrlite\\x64\\rapidocrlite.dll", dir);
        if (GetFileAttributesA(probe) != INVALID_FILE_ATTRIBUTES) {
            snprintf(g_root, sizeof g_root, "%s", dir);
            return 1;
        }
    }
    return 0;
}

int main(void)
{
    puts("== D1 local OCR E2E (RapidOCRLite + PP-OCRv6) ==");
    if (!find_root()) {
        puts("SKIP: repo root (vendor/rapidocrlite) not found");
        return 0;
    }
    char dll[MAX_PATH], det[MAX_PATH], rec[MAX_PATH], dict[MAX_PATH], fx[MAX_PATH];
    snprintf(dll, sizeof dll, "%s\\vendor\\rapidocrlite\\x64\\rapidocrlite.dll", g_root);
    snprintf(det, sizeof det, "%s\\models\\ocr\\PP-OCRv6_det_small.onnx", g_root);
    snprintf(rec, sizeof rec, "%s\\models\\ocr\\PP-OCRv6_rec_small.onnx", g_root);
    snprintf(dict, sizeof dict, "%s\\models\\ocr\\PP-OCRv6_dict.txt", g_root);
    snprintf(fx, sizeof fx, "%s\\tests\\golden\\ocr_e2e.rgba", g_root);

    /* fixture 缺失时用 Python 端预生成（见 tests/golden/README 说明），
     * 这里只检查存在性。 */
    if (GetFileAttributesA(fx) == INVALID_FILE_ATTRIBUTES) {
        printf("SKIP: fixture %s missing\n", fx);
        return 0;
    }

    /* 1. 正常打开引擎。 */
    np_ocr_status_t st;
    np_ocr_engine_t *e = np_ocr_open(dll, det, rec, dict, &st);
    CHECK(e != NULL && st == NP_OCR_OK, "engine open (real dll + models)");
    if (!e) return 1;

    /* 2. 读 fixture RGBA 并识别。 */
    FILE *f = fopen(fx, "rb");
    CHECK(f != NULL, "fixture readable");
    if (!f) { np_ocr_close(e); return 1; }
    int w = 0, h = 0;
    if (fread(&w, 4, 1, f) != 1 || fread(&h, 4, 1, f) != 1) { fclose(f); np_ocr_close(e); return 1; }
    size_t npix = (size_t)w * (size_t)h;
    unsigned char *rgba = (unsigned char *)malloc(npix * 4);
    if (!rgba || fread(rgba, 4, npix, f) != npix) {
        printf("  FAIL fixture read (%dx%d)\n", w, h);
        free(rgba); fclose(f); np_ocr_close(e); return 1;
    }
    fclose(f);
    printf("  fixture: %dx%d RGBA\n", w, h);

    np_ocr_line_t lines[16];
    int n = -1;
    np_ocr_status_t rst = np_ocr_recognize_rgba(e, rgba, w, h, lines, 16, &n);
    CHECK(rst == NP_OCR_OK, "recognize_rgba OK");
    CHECK(n >= 1, "at least one text line");
    printf("  lines=%d\n", n);
    for (int i = 0; i < n; i++)
        printf("    [%d] conf=%.3f (%d,%d %dx%d) %s\n", i, lines[i].conf,
               lines[i].x, lines[i].y, lines[i].w, lines[i].h, lines[i].text);

    /* 断言已知文本命中（fixture 由 make_ocr_fixture.py 写入
     * NP_OCR_E2E_EXPECT 环境变量描述的内容；这里对 ASCII 子串做宽松
     * 匹配：E2E OCR 与 12345 两行/一行皆可）。 */
    if (n >= 1) {
        int hit_ascii = 0, hit_digit = 0;
        for (int i = 0; i < n; i++) {
            if (strstr(lines[i].text, "E2E") && strstr(lines[i].text, "OCR")) hit_ascii = 1;
            if (strstr(lines[i].text, "12345")) hit_digit = 1;
        }
        CHECK(hit_ascii, "text \"E2E OCR\" recognized");
        CHECK(hit_digit, "text \"12345\" recognized");
    }

    /* 3. 卡片注释渲染。 */
    char note[NP_OCR_NOTE_CAP];
    CHECK(np_ocr_render_note(lines, n, note, sizeof note), "render_note ok");
    CHECK(strstr(note, "\xe6\x9c\xac\xe5\x9c\xb0") != NULL, "note has CJK header");
    printf("  note head: %.60s\n", note);

    /* 4. 输出缓冲不足：cap=1 时 ERR_CAP 且第 0 行完整。 */
    np_ocr_line_t one[1];
    int n1 = -1;
    np_ocr_status_t st1 = np_ocr_recognize_rgba(e, rgba, w, h, one, 1, &n1);
    CHECK(n1 == 1, "cap=1 -> exactly 1 line out");
    CHECK(one[0].text[0] != 0, "cap=1 line 0 non-empty");
    if (n > 1) CHECK(st1 == NP_OCR_ERR_CAP, "cap=1 -> ERR_CAP when more lines");
    else CHECK(st1 == NP_OCR_OK, "cap=1 -> OK when single line");

    /* 5. 参数负例。 */
    CHECK(np_ocr_recognize_rgba(e, NULL, 10, 10, one, 1, &n1) == NP_OCR_ERR_ARG,
          "null rgba -> ERR_ARG");
    CHECK(np_ocr_recognize_rgba(e, rgba, 0, 10, one, 1, &n1) == NP_OCR_ERR_ARG,
          "w=0 -> ERR_ARG");
    CHECK(np_ocr_recognize_rgba(e, rgba, 5000, 5000, one, 1, &n1) == NP_OCR_ERR_ARG,
          "pixels > 16MP -> ERR_ARG");

    /* 6. 引擎关闭后再识别必须失败（句柄生命周期）。 */
    np_ocr_close(e);
    /* e 已释放——只验证 close 后 reopen 干净可用。 */
    np_ocr_engine_t *e2 = np_ocr_open(dll, det, rec, dict, &st);
    CHECK(e2 != NULL, "reopen after close");
    if (e2) {
        int n2 = -1;
        np_ocr_status_t st2 = np_ocr_recognize_rgba(e2, rgba, w, h, one, 1, &n2);
        printf("  reopen recognize: %s (n=%d, err=\"%.80s\")\n",
               np_ocr_status_name(st2), n2, np_ocr_last_error(e2));
        CHECK(n2 == 1 && one[0].text[0] != 0, "recognize after reopen");
        /* fixture 两行、cap=1：ERR_CAP 是正确语义（识别成功，缓冲不足）。 */
        CHECK(st2 == NP_OCR_ERR_CAP || st2 == NP_OCR_OK, "reopen status sane");
        np_ocr_close(e2);
    }

    /* 7. 负例：模型路径不存在 -> ERR_MODEL（真实 DLL 加载成功但创建失败）。 */
    np_ocr_engine_t *e3 = np_ocr_open(dll, "no-such-det.onnx", rec, dict, &st);
    CHECK(e3 == NULL && st == NP_OCR_ERR_MODEL, "missing det model -> ERR_MODEL");

    free(rgba);
    if (g_fails == 0) printf("E2E ALL PASSED\n");
    else printf("E2E FAILED (%d)\n", g_fails);
    return g_fails == 0 ? 0 : 1;
}
