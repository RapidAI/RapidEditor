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

/* ---- bundled layout discovery ----------------------------------------
 * v1.3.14 shipped models under <exe>/ocr/ while the runtime searches
 * <exe>/models/ocr/. The explicit-path E2E above cannot catch that: the app
 * uses np_ocr_open_bundled(). Stage both layouts in a temp tree and drive
 * that exact entry point.
 */
static void del_tree(const char *dir)
{
    char pat[MAX_PATH];
    snprintf(pat, sizeof pat, "%s\\*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        char child[MAX_PATH];
        snprintf(child, sizeof child, "%s\\%s", dir, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            del_tree(child);
        } else {
            DeleteFileA(child);
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    RemoveDirectoryA(dir);
    /* A loaded rapidocrlite.dll can stay mapped until process exit, so the
     * final cleanup may leave that one copy. The fixed directory name means
     * the next run's del_tree(root) removes it; nothing accumulates. */
}

static int copy_to(const char *src, const char *dst)
{
    return CopyFileA(src, dst, FALSE) != 0;
}

static void test_bundled_layout(const char *dll, const char *det,
                                const char *rec, const char *dict,
                                const char *fx)
{
    char tmp[MAX_PATH], root[MAX_PATH];
    if (!GetTempPathA(sizeof tmp, tmp)) {
        CHECK(0, "bundled: GetTempPathA");
        return;
    }
    /* Fixed name: a crashed earlier run leaves a dir we can clean next time.
     * (PID-suffixed names accumulated stale dll copies when cleanup failed.) */
    snprintf(root, sizeof root, "%sre-ocr-bundled", tmp);
    del_tree(root);

    char ok[MAX_PATH], ok_models[MAX_PATH], ok_ocr[MAX_PATH];
    char bad[MAX_PATH], bad_ocr[MAX_PATH];
    snprintf(ok, sizeof ok, "%s\\ok", root);
    snprintf(ok_models, sizeof ok_models, "%s\\models", ok);
    snprintf(ok_ocr, sizeof ok_ocr, "%s\\ocr", ok_models);
    snprintf(bad, sizeof bad, "%s\\bad", root);
    snprintf(bad_ocr, sizeof bad_ocr, "%s\\ocr", bad);
    /* CreateDirectoryA only creates one level; parents must come first. */
    CreateDirectoryA(root, NULL);
    CreateDirectoryA(ok, NULL);
    CreateDirectoryA(ok_models, NULL);
    CreateDirectoryA(ok_ocr, NULL);
    CreateDirectoryA(bad, NULL);
    CreateDirectoryA(bad_ocr, NULL);

    char dll_ok[MAX_PATH], det_ok[MAX_PATH], rec_ok[MAX_PATH], dict_ok[MAX_PATH];
    snprintf(dll_ok, sizeof dll_ok, "%s\\rapidocrlite.dll", ok);
    snprintf(det_ok, sizeof det_ok, "%s\\PP-OCRv6_det_small.onnx", ok_ocr);
    snprintf(rec_ok, sizeof rec_ok, "%s\\PP-OCRv6_rec_small.onnx", ok_ocr);
    snprintf(dict_ok, sizeof dict_ok, "%s\\PP-OCRv6_dict.txt", ok_ocr);
    int staged = copy_to(dll, dll_ok) & copy_to(det, det_ok) &
                 copy_to(rec, rec_ok) & copy_to(dict, dict_ok);
    CHECK(staged, "bundled: staged models/ocr layout with in-dir dll");
    if (!staged) { del_tree(root); return; }

    /* v1.3.14 layout: model directly under <exe>/ocr/, no models/ parent. */
    char det_bad[MAX_PATH];
    snprintf(det_bad, sizeof det_bad, "%s\\PP-OCRv6_det_small.onnx", bad_ocr);
    CHECK(copy_to(det, det_bad), "bundled: staged old ocr/ layout");

    char exe_ok[MAX_PATH], exe_bad[MAX_PATH];
    snprintf(exe_ok, sizeof exe_ok, "%s\\RapidEditor.exe", ok);
    snprintf(exe_bad, sizeof exe_bad, "%s\\RapidEditor.exe", bad);
    np_ocr_status_t st;
    np_ocr_engine_t *e = np_ocr_open_bundled(exe_ok, &st);
    CHECK(e != NULL && st == NP_OCR_OK, "bundled: models/ocr discovered");
    if (e) {
        FILE *f = fopen(fx, "rb");
        if (f) {
            int w = 0, h = 0;
            if (fread(&w, 4, 1, f) == 1 && fread(&h, 4, 1, f) == 1) {
                size_t npix = (size_t)w * (size_t)h;
                unsigned char *rgba = (unsigned char *)malloc(npix * 4);
                if (rgba && fread(rgba, 4, npix, f) == npix) {
                    np_ocr_line_t lines[16];
                    int n = -1;
                    np_ocr_status_t rst = np_ocr_recognize_rgba(
                        e, rgba, w, h, lines, 16, &n);
                    CHECK(rst == NP_OCR_OK && n >= 1,
                          "bundled: discovered engine recognizes fixture");
                } else {
                    CHECK(0, "bundled: fixture pixel read");
                }
                free(rgba);
            } else {
                CHECK(0, "bundled: fixture header read");
            }
            fclose(f);
        } else {
            CHECK(0, "bundled: fixture open");
        }
        np_ocr_close(e);
    }

    np_ocr_status_t st_bad;
    np_ocr_engine_t *e_bad = np_ocr_open_bundled(exe_bad, &st_bad);
    CHECK(e_bad == NULL, "bundled: old ocr/ layout fails closed");
    if (e_bad) np_ocr_close(e_bad);

    /* Development tree: exe in a subdir, assets found by walking up. */
    char dev_exe[MAX_PATH];
    snprintf(dev_exe, sizeof dev_exe, "%s\\build-preflight\\RapidEditor.exe", g_root);
    np_ocr_status_t st_dev;
    np_ocr_engine_t *e_dev = np_ocr_open_bundled(dev_exe, &st_dev);
    CHECK(e_dev != NULL && st_dev == NP_OCR_OK,
          "bundled: dev tree parent lookup");
    if (e_dev) np_ocr_close(e_dev);

    del_tree(root);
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

    /* 8. Runtime layout discovery — the np_ocr_open_bundled() path the app
     * actually uses, including the v1.3.14 wrong-layout regression. */
    puts("  == bundled layout discovery ==");
    test_bundled_layout(dll, det, rec, dict, fx);

    free(rgba);
    if (g_fails == 0) printf("E2E ALL PASSED\n");
    else printf("E2E FAILED (%d)\n", g_fails);
    return g_fails == 0 ? 0 : 1;
}
