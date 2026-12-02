/* np_ocr.c — RapidOCRLite C ABI 动态加载封装实现。
 *
 * 通过 LoadLibrary + GetProcAddress 绑定 rpocr_* 导出，不做链接期依赖；
 * #include vendor 头仅为取结构体布局与常量（RPOCR_NO_OPTIONS_INIT_MACRO
 * 关闭其内联宏，全部符号走函数指针）。引擎句柄销毁前必须先释放识别结果，
 * 顺序在 np_ocr_recognize_rgba 内保证。
 */
#include "np_ocr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Local OCR ships as a Windows DLL (LoadLibrary/GetProcAddress), so the
 * engine backend is Windows-only. Other platforms still compile this module
 * (it is in the shared CMake source list) with a fail-closed stub; the
 * text renderer below stays available everywhere. */
#if defined(_WIN32)
#include <windows.h>
#define RPOCR_NO_OPTIONS_INIT_MACRO
#include "rapidocrlite/rapidocrlite.h"
#endif

const char *np_ocr_status_name(np_ocr_status_t st)
{
    switch (st) {
    case NP_OCR_OK:            return "OK";
    case NP_OCR_ERR_ARG:       return "ERR_ARG";
    case NP_OCR_ERR_BACKEND:   return "ERR_BACKEND";
    case NP_OCR_ERR_MODEL:     return "ERR_MODEL";
    case NP_OCR_ERR_NOMEM:     return "ERR_NOMEM";
    case NP_OCR_ERR_RECOGNIZE: return "ERR_RECOGNIZE";
    case NP_OCR_ERR_CAP:       return "ERR_CAP";
    }
    return "UNKNOWN";
}

#if defined(_WIN32)
struct np_ocr_engine {
    HMODULE dll;
    rpocr_ocr *ocr;
    char errmsg[NP_OCR_ERRMSG_CAP];
};

typedef void (*fn_options_init_ex)(rpocr_options *, size_t);
typedef rpocr_ocr *(*fn_create)(const char *, const char *, const char *,
                                const rpocr_options *);
typedef void (*fn_destroy)(rpocr_ocr *);
typedef int (*fn_recognize)(rpocr_ocr *, const rpocr_image *, rpocr_result *);
typedef void (*fn_result_free)(rpocr_result *);
typedef const char *(*fn_last_error)(void);

const char *np_ocr_last_error(np_ocr_engine_t *e)
{
    return e ? e->errmsg : "";
}

static void set_err(np_ocr_engine_t *e, const char *fmt, const char *detail)
{
    if (!e) return;
    snprintf(e->errmsg, sizeof e->errmsg, "%s%s%s", fmt,
             detail && detail[0] ? ": " : "", detail ? detail : "");
}

/* exe 同目录与其 vendor/rapidocrlite/x64/ 子目录，最后 CWD。 */
static HMODULE load_default_dll(void)
{
    char path[MAX_PATH];
    char dir[MAX_PATH];
    UINT n = GetModuleFileNameA(NULL, dir, (DWORD)sizeof dir);
    if (n > 0 && n < sizeof dir) {
        char *slash = strrchr(dir, '\\');
        if (slash) *slash = 0;
        snprintf(path, sizeof path, "%s\\rapidocrlite.dll", dir);
        HMODULE h = LoadLibraryA(path);
        if (h) return h;
        snprintf(path, sizeof path,
                 "%s\\vendor\\rapidocrlite\\x64\\rapidocrlite.dll", dir);
        h = LoadLibraryA(path);
        if (h) return h;
    }
    return LoadLibraryA("rapidocrlite.dll");
}

np_ocr_engine_t *np_ocr_open(const char *dll_path, const char *det,
                             const char *rec, const char *dict,
                             np_ocr_status_t *err)
{
    if (err) *err = NP_OCR_OK;
    if (!det || !rec || !dict || !det[0] || !rec[0] || !dict[0]) {
        if (err) *err = NP_OCR_ERR_ARG;
        return NULL;
    }

    np_ocr_engine_t *e = (np_ocr_engine_t *)calloc(1, sizeof *e);
    if (!e) { if (err) *err = NP_OCR_ERR_NOMEM; return NULL; }

    e->dll = dll_path && dll_path[0] ? LoadLibraryA(dll_path) : load_default_dll();
    if (!e->dll) {
        set_err(e, "rapidocrlite.dll 加载失败",
                dll_path && dll_path[0] ? dll_path : "(默认搜索路径)");
        if (err) *err = NP_OCR_ERR_BACKEND;
        free(e);
        return NULL;
    }

    /* 全部导出绑定；缺一个即视为后端不可用（fail-closed）。 */
    fn_options_init_ex p_init =
        (fn_options_init_ex)(void *)GetProcAddress(e->dll, "rpocr_options_init_ex");
    fn_create p_create = (fn_create)(void *)GetProcAddress(e->dll, "rpocr_create");
    fn_destroy p_destroy = (fn_destroy)(void *)GetProcAddress(e->dll, "rpocr_destroy");
    fn_recognize p_rec =
        (fn_recognize)(void *)GetProcAddress(e->dll, "rpocr_recognize");
    fn_result_free p_free =
        (fn_result_free)(void *)GetProcAddress(e->dll, "rpocr_result_free");
    fn_last_error p_last =
        (fn_last_error)(void *)GetProcAddress(e->dll, "rpocr_last_error");
    if (!p_init || !p_create || !p_destroy || !p_rec || !p_free || !p_last) {
        set_err(e, "DLL 导出不完整", "rpocr_*");
        if (err) *err = NP_OCR_ERR_BACKEND;
        FreeLibrary(e->dll);
        free(e);
        return NULL;
    }

    rpocr_options opt;
    memset(&opt, 0, sizeof opt);
    p_init(&opt, sizeof opt);
    e->ocr = p_create(det, rec, dict, &opt);
    if (!e->ocr) {
        set_err(e, "OCR 引擎创建失败", p_last());
        if (err) *err = NP_OCR_ERR_MODEL;
        FreeLibrary(e->dll);
        free(e);
        return NULL;
    }
    return e;
}

void np_ocr_close(np_ocr_engine_t *e)
{
    if (!e) return;
    if (e->ocr) {
        fn_destroy p_destroy =
            (fn_destroy)(void *)GetProcAddress(e->dll, "rpocr_destroy");
        if (p_destroy) p_destroy(e->ocr);
    }
    if (e->dll) FreeLibrary(e->dll);
    free(e);
}

static void copy_line(const rpocr_text_box *tb, np_ocr_line_t *out)
{
    memset(out, 0, sizeof *out);
    if (tb->text) {
        size_t n = strlen(tb->text);
        if (n >= NP_OCR_TEXT_CAP) n = NP_OCR_TEXT_CAP - 1;
        memcpy(out->text, tb->text, n);
    }
    out->conf = tb->confidence;
    out->x = tb->bbox_x;
    out->y = tb->bbox_y;
    out->w = tb->bbox_w;
    out->h = tb->bbox_h;
}

np_ocr_status_t np_ocr_recognize_rgba(np_ocr_engine_t *e,
                                      const unsigned char *rgba, int w, int h,
                                      np_ocr_line_t *out, int cap, int *out_n)
{
    if (out_n) *out_n = 0;
    if (!e || !e->ocr || !rgba || w <= 0 || h <= 0 || !out || cap <= 0 ||
        (size_t)w * (size_t)h > 16000000u) {
        set_err(e, "参数非法", NULL);
        return NP_OCR_ERR_ARG;
    }

    fn_recognize p_rec = (fn_recognize)(void *)GetProcAddress(e->dll, "rpocr_recognize");
    fn_result_free p_free =
        (fn_result_free)(void *)GetProcAddress(e->dll, "rpocr_result_free");
    fn_last_error p_last = (fn_last_error)(void *)GetProcAddress(e->dll, "rpocr_last_error");
    if (!p_rec || !p_free || !p_last) {
        set_err(e, "DLL 导出不完整", "rpocr_recognize");
        return NP_OCR_ERR_BACKEND;
    }

    /* RGBA -> packed RGB（引擎契约）。 */
    size_t npix = (size_t)w * (size_t)h;
    unsigned char *rgb = (unsigned char *)malloc(npix * 3);
    if (!rgb) return NP_OCR_ERR_NOMEM;
    for (size_t i = 0; i < npix; i++) {
        rgb[i * 3 + 0] = rgba[i * 4 + 0];
        rgb[i * 3 + 1] = rgba[i * 4 + 1];
        rgb[i * 3 + 2] = rgba[i * 4 + 2];
    }

    rpocr_image im;
    im.width = w;
    im.height = h;
    im.rgb = rgb;
    rpocr_result res;
    memset(&res, 0, sizeof res);
    int rc = p_rec(e->ocr, &im, &res);
    free(rgb);
    if (rc != RPOCR_OK) {
        set_err(e, "识别失败", p_last());
        return NP_OCR_ERR_RECOGNIZE;
    }

    np_ocr_status_t st = NP_OCR_OK;
    size_t n = res.count < (size_t)cap ? res.count : (size_t)cap;
    for (size_t i = 0; i < n; i++)
        copy_line(&res.items[i], &out[i]);
    if (res.count > (size_t)cap) st = NP_OCR_ERR_CAP;
    if (out_n) *out_n = (int)n;
    p_free(&res);
    return st;
}

#else  /* !_WIN32 — no local OCR runtime on this platform */

const char *np_ocr_last_error(np_ocr_engine_t *e)
{
    (void)e;
    return "本地 OCR 仅支持 Windows";
}

np_ocr_engine_t *np_ocr_open(const char *dll_path, const char *det,
                             const char *rec, const char *dict,
                             np_ocr_status_t *err)
{
    (void)dll_path; (void)det; (void)rec; (void)dict;
    if (err) *err = NP_OCR_ERR_BACKEND;
    return NULL;
}

void np_ocr_close(np_ocr_engine_t *e) { (void)e; }

np_ocr_status_t np_ocr_recognize_rgba(np_ocr_engine_t *e,
                                      const unsigned char *rgba, int w, int h,
                                      np_ocr_line_t *out, int cap, int *out_n)
{
    (void)e; (void)rgba; (void)w; (void)h; (void)out; (void)cap;
    if (out_n) *out_n = 0;
    return NP_OCR_ERR_BACKEND;
}

#endif  /* _WIN32 */

bool np_ocr_render_note(const np_ocr_line_t *lines, int n,
                        char *out, size_t ocap)
{
    char tmp[NP_OCR_NOTE_CAP];
    if (!out || ocap == 0) return false;
    tmp[0] = 0;
    if (n < 0 || (n > 0 && !lines)) return false;
    if (n == 0) {
        int wr = snprintf(tmp, sizeof tmp, "本地 OCR：未检出文本");
        if (wr < 0 || (size_t)wr >= sizeof tmp) return false;
        if ((size_t)wr >= ocap) return false;   /* 不写半截文本 */
        memcpy(out, tmp, (size_t)wr + 1);
        return true;
    }

    int chars = 0;
    for (int i = 0; i < n; i++) {
        /* 粗略 UTF-8 字符计数：>=0xC0 视为新字符起点，续字节(0x80..0xBF)不计。 */
        for (const char *p = lines[i].text; *p; p++)
            if (((unsigned char)*p & 0xC0) != 0x80) chars++;
    }
    size_t pos = 0;
    int wr = snprintf(tmp + pos, sizeof tmp - pos,
                      "本地 OCR：检出 %d 行，共约 %d 字符\n", n, chars);
    if (wr < 0 || (size_t)wr >= sizeof tmp - pos) return false;
    pos += (size_t)wr;
    for (int i = 0; i < n; i++) {
        /* 仅压 C0 控制字符（含 DEL）为空格；其余原样保留——注意 char
         * 有符号，UTF-8 字节（>=0x80）必须按 unsigned char 判断，
         * 否则中文会被误当控制字符压成空格。 */
        char clean[NP_OCR_TEXT_CAP];
        size_t j = 0;
        for (const char *p = lines[i].text; *p && j < sizeof clean - 1; p++) {
            unsigned char c = (unsigned char)*p;
            clean[j++] = (c >= 32 && c != 127) ? (char)c : ' ';
        }
        clean[j] = 0;
        wr = snprintf(tmp + pos, sizeof tmp - pos, "  [%d] (%d,%d %dx%d) %.2f %s\n",
                      i, lines[i].x, lines[i].y, lines[i].w, lines[i].h,
                      lines[i].conf, clean);
        if (wr < 0 || (size_t)wr >= sizeof tmp - pos) return false;
        pos += (size_t)wr;
    }
    if (pos >= ocap) return false;      /* 不写半截文本 */
    memcpy(out, tmp, pos + 1);
    return true;
}
