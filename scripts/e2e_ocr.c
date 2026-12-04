/* e2e_ocr.c — D1 本地 OCR 端到端：真实 RapidOCRLite 平台库 + 打包模型。
 *
 * 前置（相对仓库根运行，或用 exe 路径回退）：
 *   - vendor/rapidocrlite/<platform>/<libname>
 *   - models/ocr/PP-OCRv6_det_small.onnx / PP-OCRv6_rec_small.onnx /
 *     PP-OCRv6_dict.txt
 *   - 一张含已知文本的 RGBA raw（fixture：tests/golden/ocr_e2e.rgba，
 *     320x120，"E2E OCR 你好 12345"）
 * 任何环境缺件时优雅 SKIP（exit 0），CI 无 vendor 时同样通过。
 * 产物（解包临时目录）落在临时目录，不污染仓库。
 *
 * 平台：Windows 用 Win32 API，macOS/Linux 用 POSIX + dlopen；测试逻辑
 * 四平台共用一份，避免 POSIX 上"静态产物校验通过但运行时加载失败"的盲区。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "np_ocr.h"

#if defined(_WIN32)
#include <windows.h>
#define E2E_PATH_MAX      MAX_PATH
#define E2E_SEP_C         '\\'
#define E2E_SEP           "\\"
#define E2E_EXE_NAME      "RapidEditor.exe"
#define E2E_LIB_NAME      "rapidocrlite.dll"
#define E2E_LIB_SUBDIR    "vendor\\rapidocrlite\\x64"
#elif defined(__APPLE__)
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>
#include <limits.h>
#include <mach-o/dyld.h>
#define E2E_PATH_MAX      PATH_MAX
#define E2E_SEP_C         '/'
#define E2E_SEP           "/"
#define E2E_EXE_NAME      "RapidEditor"
#define E2E_LIB_NAME      "librapidocrlite.5.0.0.dylib"
#if defined(__arm64__) || defined(__aarch64__)
#define E2E_LIB_SUBDIR    "vendor/rapidocrlite/macos_arm64"
#else
#define E2E_LIB_SUBDIR    "vendor/rapidocrlite/macos_x86_64"
#endif
#else
#include <sys/stat.h>
#include <sys/types.h>
#include <dirent.h>
#include <unistd.h>
#include <limits.h>
#include <errno.h>
#define E2E_PATH_MAX      PATH_MAX
#define E2E_SEP_C         '/'
#define E2E_SEP           "/"
#define E2E_EXE_NAME      "RapidEditor"
#define E2E_LIB_NAME      "librapidocrlite.so.5.0.0"
#if defined(__aarch64__)
#define E2E_LIB_SUBDIR    "vendor/rapidocrlite/linux_aarch64"
#else
#define E2E_LIB_SUBDIR    "vendor/rapidocrlite/linux_x86_64"
#endif
#endif

static int g_fails = 0;
#define CHECK(cond, msg) do { if (cond) printf("  PASS %s\n", msg); \
    else { printf("  FAIL %s\n", msg); g_fails++; } } while (0)

static char g_root[E2E_PATH_MAX];

/* ---- small portable filesystem helpers ------------------------------- */
static int e2e_file_exists(const char *path)
{
#if defined(_WIN32)
    return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
#else
    struct stat st;
    return stat(path, &st) == 0;
#endif
}

static int e2e_temp_base(char *buf, size_t cap)
{
#if defined(_WIN32)
    return GetTempPathA((DWORD)cap, buf) != 0;
#else
    const char *t = getenv("TMPDIR");
    if (!t || !*t) t = "/tmp";
    if (strlen(t) + 2 > cap) return 0;
    snprintf(buf, cap, "%s/", t);
    return 1;
#endif
}

static void e2e_mkdir_one(const char *dir)
{
#if defined(_WIN32)
    CreateDirectoryA(dir, NULL);
#else
    mkdir(dir, 0777);
#endif
}

/* CreateDirectoryA/mkdir only create one level; create parents first. */
static void e2e_mkdir_p(const char *path)
{
    char buf[E2E_PATH_MAX];
    size_t n = strlen(path);
    if (n == 0 || n >= sizeof buf) return;
    memcpy(buf, path, n + 1);
    for (char *p = buf + 1; *p; p++) {
        if (*p == E2E_SEP_C) {
            *p = 0;
            e2e_mkdir_one(buf);
            *p = E2E_SEP_C;
        }
    }
    e2e_mkdir_one(buf);
}

static void e2e_del_tree(const char *dir)
{
#if defined(_WIN32)
    char pat[E2E_PATH_MAX];
    snprintf(pat, sizeof pat, "%s%s*", dir, E2E_SEP);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        char child[E2E_PATH_MAX];
        snprintf(child, sizeof child, "%s%s%s", dir, E2E_SEP, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            e2e_del_tree(child);
        } else {
            DeleteFileA(child);
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    RemoveDirectoryA(dir);
    /* A loaded rapidocrlite.dll can stay mapped until process exit, so the
     * final cleanup may leave that one copy. The fixed directory name means
     * the next run's del_tree(root) removes it; nothing accumulates. */
#else
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        char child[E2E_PATH_MAX];
        snprintf(child, sizeof child, "%s%s%s", dir, E2E_SEP, de->d_name);
        struct stat st;
        if (lstat(child, &st) == 0 && S_ISDIR(st.st_mode)) {
            e2e_del_tree(child);
        } else {
            unlink(child);
        }
    }
    closedir(d);
    rmdir(dir);
#endif
}

static int e2e_copy_file(const char *src, const char *dst)
{
#if defined(_WIN32)
    return CopyFileA(src, dst, FALSE) != 0;
#else
    unsigned char buf[65536];
    FILE *s = fopen(src, "rb");
    FILE *d = s ? fopen(dst, "wb") : NULL;
    size_t r;
    int ok = (s != NULL && d != NULL);
    if (ok) {
        while ((r = fread(buf, 1, sizeof buf, s)) > 0) {
            if (fwrite(buf, 1, r, d) != r) { ok = 0; break; }
        }
        if (ferror(s)) ok = 0;
    }
    if (s) fclose(s);
    if (d) fclose(d);
    if (!ok) remove(dst);
    return ok;
#endif
}

static int e2e_exe_path(char *buf, size_t cap)
{
#if defined(_WIN32)
    DWORD n = GetModuleFileNameA(NULL, buf, (DWORD)cap);
    return n > 0 && n < cap;
#elif defined(__APPLE__)
    uint32_t n = (uint32_t)cap;
    return _NSGetExecutablePath(buf, &n) == 0;
#else
    ssize_t n = readlink("/proc/self/exe", buf, cap - 1);
    if (n <= 0) return 0;
    buf[n] = 0;
    return 1;
#endif
}

static int find_root(void)
{
    /* 优先 CWD（脚本一般从仓库根跑测试）；否则回退 exe 同目录树上找。 */
#if defined(_WIN32)
    {
        DWORD n = GetCurrentDirectoryA((DWORD)sizeof g_root, g_root);
        if (n == 0 || n >= sizeof g_root) return 0;
    }
#else
    if (!getcwd(g_root, sizeof g_root)) return 0;
#endif
    char probe[E2E_PATH_MAX];
    snprintf(probe, sizeof probe, "%s%s%s%s%s",
             g_root, E2E_SEP, E2E_LIB_SUBDIR, E2E_SEP, E2E_LIB_NAME);
    if (e2e_file_exists(probe)) return 1;
    /* exe 在 build/ 或临时目录下：向上最多 4 层找 vendor。 */
    char dir[E2E_PATH_MAX];
    if (!e2e_exe_path(dir, sizeof dir)) return 0;
    for (int i = 0; i < 4; i++) {
        char *slash = strrchr(dir, E2E_SEP_C);
        if (!slash) break;
        *slash = 0;
        snprintf(probe, sizeof probe, "%s%s%s%s%s",
                 dir, E2E_SEP, E2E_LIB_SUBDIR, E2E_SEP, E2E_LIB_NAME);
        if (e2e_file_exists(probe)) {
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
static void test_bundled_layout(const char *lib, const char *det,
                                const char *rec, const char *dict,
                                const char *fx)
{
    char tmp[E2E_PATH_MAX], root[E2E_PATH_MAX];
    if (!e2e_temp_base(tmp, sizeof tmp)) {
        CHECK(0, "bundled: temp dir");
        return;
    }
    /* Fixed name: a crashed earlier run leaves a dir we can clean next time.
     * (PID-suffixed names accumulated stale library copies when cleanup
     * failed on Windows.) */
    snprintf(root, sizeof root, "%sre-ocr-bundled", tmp);
    e2e_del_tree(root);

    char ok[E2E_PATH_MAX], ok_models[E2E_PATH_MAX], ok_ocr[E2E_PATH_MAX];
    char bad[E2E_PATH_MAX], bad_ocr[E2E_PATH_MAX];
    snprintf(ok, sizeof ok, "%s%sok", root, E2E_SEP);
    snprintf(ok_models, sizeof ok_models, "%s%smodels", ok, E2E_SEP);
    snprintf(ok_ocr, sizeof ok_ocr, "%s%socr", ok_models, E2E_SEP);
    snprintf(bad, sizeof bad, "%s%sbad", root, E2E_SEP);
    snprintf(bad_ocr, sizeof bad_ocr, "%s%socr", bad, E2E_SEP);
    e2e_mkdir_p(ok_ocr);
    e2e_mkdir_p(bad_ocr);

    char lib_ok[E2E_PATH_MAX], det_ok[E2E_PATH_MAX], rec_ok[E2E_PATH_MAX],
         dict_ok[E2E_PATH_MAX];
    snprintf(lib_ok, sizeof lib_ok, "%s%s%s", ok, E2E_SEP, E2E_LIB_NAME);
    snprintf(det_ok, sizeof det_ok, "%s%sPP-OCRv6_det_small.onnx", ok_ocr, E2E_SEP);
    snprintf(rec_ok, sizeof rec_ok, "%s%sPP-OCRv6_rec_small.onnx", ok_ocr, E2E_SEP);
    snprintf(dict_ok, sizeof dict_ok, "%s%sPP-OCRv6_dict.txt", ok_ocr, E2E_SEP);
    int staged = e2e_copy_file(lib, lib_ok) & e2e_copy_file(det, det_ok) &
                 e2e_copy_file(rec, rec_ok) & e2e_copy_file(dict, dict_ok);
    CHECK(staged, "bundled: staged models/ocr layout with in-dir library");
    if (!staged) { e2e_del_tree(root); return; }

    /* v1.3.14 layout: model directly under <exe>/ocr/, no models/ parent. */
    char det_bad[E2E_PATH_MAX];
    snprintf(det_bad, sizeof det_bad, "%s%sPP-OCRv6_det_small.onnx", bad_ocr, E2E_SEP);
    CHECK(e2e_copy_file(det, det_bad), "bundled: staged old ocr/ layout");

    char exe_ok[E2E_PATH_MAX], exe_bad[E2E_PATH_MAX];
    snprintf(exe_ok, sizeof exe_ok, "%s%s%s", ok, E2E_SEP, E2E_EXE_NAME);
    snprintf(exe_bad, sizeof exe_bad, "%s%s%s", bad, E2E_SEP, E2E_EXE_NAME);
    np_ocr_status_t st;
    np_ocr_engine_t *e = np_ocr_open_bundled(exe_ok, &st);
    CHECK(e != NULL && st == NP_OCR_OK, "bundled: models/ocr discovered");
    if (!e) printf("  bundled open status: %s\n", np_ocr_status_name(st));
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
    char dev_exe[E2E_PATH_MAX];
    snprintf(dev_exe, sizeof dev_exe, "%s%sbuild-preflight%s%s",
             g_root, E2E_SEP, E2E_SEP, E2E_EXE_NAME);
    np_ocr_status_t st_dev;
    np_ocr_engine_t *e_dev = np_ocr_open_bundled(dev_exe, &st_dev);
    CHECK(e_dev != NULL && st_dev == NP_OCR_OK,
          "bundled: dev tree parent lookup");
    if (e_dev) np_ocr_close(e_dev);

    e2e_del_tree(root);
}

int main(void)
{
    puts("== D1 local OCR E2E (RapidOCRLite + PP-OCRv6) ==");
    if (!find_root()) {
        puts("SKIP: repo root (vendor/rapidocrlite) not found");
        return 0;
    }
    char lib[E2E_PATH_MAX], det[E2E_PATH_MAX], rec[E2E_PATH_MAX],
         dict[E2E_PATH_MAX], fx[E2E_PATH_MAX];
    snprintf(lib, sizeof lib, "%s%s%s%s%s",
             g_root, E2E_SEP, E2E_LIB_SUBDIR, E2E_SEP, E2E_LIB_NAME);
    snprintf(det, sizeof det, "%s%smodels%socr%sPP-OCRv6_det_small.onnx",
             g_root, E2E_SEP, E2E_SEP, E2E_SEP);
    snprintf(rec, sizeof rec, "%s%smodels%socr%sPP-OCRv6_rec_small.onnx",
             g_root, E2E_SEP, E2E_SEP, E2E_SEP);
    snprintf(dict, sizeof dict, "%s%smodels%socr%sPP-OCRv6_dict.txt",
             g_root, E2E_SEP, E2E_SEP, E2E_SEP);
    snprintf(fx, sizeof fx, "%s%stests%sgolden%socr_e2e.rgba",
             g_root, E2E_SEP, E2E_SEP, E2E_SEP);

    /* fixture 缺失时用 Python 端预生成（见 tests/golden/README 说明），
     * 这里只检查存在性。 */
    if (!e2e_file_exists(fx)) {
        printf("SKIP: fixture %s missing\n", fx);
        return 0;
    }

    /* 1. 正常打开引擎。 */
    np_ocr_status_t st;
    np_ocr_engine_t *e = np_ocr_open(lib, det, rec, dict, &st);
    CHECK(e != NULL && st == NP_OCR_OK, "engine open (real library + models)");
    if (!e) {
        printf("  engine open status: %s\n", np_ocr_status_name(st));
        return 1;
    }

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
    np_ocr_engine_t *e2 = np_ocr_open(lib, det, rec, dict, &st);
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

    /* 7. 负例：模型路径不存在 -> ERR_MODEL（真实库加载成功但创建失败）。 */
    np_ocr_engine_t *e3 = np_ocr_open(lib, "no-such-det.onnx", rec, dict, &st);
    CHECK(e3 == NULL && st == NP_OCR_ERR_MODEL, "missing det model -> ERR_MODEL");

    /* 8. Runtime layout discovery — the np_ocr_open_bundled() path the app
     * actually uses, including the v1.3.14 wrong-layout regression. */
    puts("  == bundled layout discovery ==");
    test_bundled_layout(lib, det, rec, dict, fx);

    free(rgba);
    if (g_fails == 0) printf("E2E ALL PASSED\n");
    else printf("E2E FAILED (%d)\n", g_fails);
    return g_fails == 0 ? 0 : 1;
}
