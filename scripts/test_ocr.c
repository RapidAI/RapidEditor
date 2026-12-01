/* test_ocr.c — np_ocr 单元测试。
 *
 * 引擎层不依赖真实 DLL：dll 缺失/导出缺失路径用必然失败的方式驱动
 * （不存在的 DLL 路径 -> ERR_BACKEND；非法参数 -> ERR_ARG），在任意
 * 环境下确定性成立。真实 DLL + 真实模型的识别闭环由 scripts/e2e_ocr.c
 * 覆盖（环境相关，不入常规套件）。
 */
#include <stdio.h>
#include <string.h>
#include "np_ocr.h"

static int g_checks = 0;
#define CHECK(cond) do { g_checks++; if (!(cond)) { \
    printf("FAIL %d: %s\n", g_checks, #cond); return 1; } } while (0)

static int test_status_names(void)
{
    CHECK(strcmp(np_ocr_status_name(NP_OCR_OK), "OK") == 0);
    CHECK(strcmp(np_ocr_status_name(NP_OCR_ERR_ARG), "ERR_ARG") == 0);
    CHECK(strcmp(np_ocr_status_name(NP_OCR_ERR_BACKEND), "ERR_BACKEND") == 0);
    CHECK(strcmp(np_ocr_status_name(NP_OCR_ERR_MODEL), "ERR_MODEL") == 0);
    CHECK(strcmp(np_ocr_status_name(NP_OCR_ERR_NOMEM), "ERR_NOMEM") == 0);
    CHECK(strcmp(np_ocr_status_name(NP_OCR_ERR_RECOGNIZE), "ERR_RECOGNIZE") == 0);
    CHECK(strcmp(np_ocr_status_name(NP_OCR_ERR_CAP), "ERR_CAP") == 0);
    CHECK(strcmp(np_ocr_status_name((np_ocr_status_t)99), "UNKNOWN") == 0);
    return 0;
}

static int test_open_arg_validation(void)
{
    np_ocr_status_t st;
    /* 全空参数 -> ERR_ARG，不触碰 DLL。 */
    CHECK(np_ocr_open(NULL, NULL, NULL, NULL, &st) == NULL);
    CHECK(st == NP_OCR_ERR_ARG);
    CHECK(np_ocr_open("x.dll", NULL, "r", "d", &st) == NULL);
    CHECK(st == NP_OCR_ERR_ARG);
    CHECK(np_ocr_open("x.dll", "d", "", "d", &st) == NULL);
    CHECK(st == NP_OCR_ERR_ARG);
    CHECK(np_ocr_open("x.dll", "d", "r", "", &st) == NULL);
    CHECK(st == NP_OCR_ERR_ARG);
    /* err 可为 NULL（调用方不关心）。 */
    CHECK(np_ocr_open("x.dll", NULL, NULL, NULL, NULL) == NULL);
    return 0;
}

static int test_open_backend_missing(void)
{
    np_ocr_status_t st;
    /* 不存在的 DLL -> ERR_BACKEND，fail-closed 无泄漏（ASan/页堆由外层把关）。 */
    CHECK(np_ocr_open("no-such-dll-xyz.dll", "det.onnx", "rec.onnx",
                      "dict.txt", &st) == NULL);
    CHECK(st == NP_OCR_ERR_BACKEND);
    return 0;
}

static int test_render_note(void)
{
    char buf[NP_OCR_NOTE_CAP];

    /* 空结果。 */
    CHECK(np_ocr_render_note(NULL, 0, buf, sizeof buf));
    CHECK(strstr(buf, "未检出文本") != NULL);

    /* cap 不足 -> false 且不写半截文本（首字节未动）。 */
    char tiny[16];
    tiny[0] = 'Q';
    CHECK(!np_ocr_render_note(NULL, 0, tiny, sizeof tiny));
    CHECK(tiny[0] == 'Q');   /* 不写半截：返回 false 时内容未变 */

    /* 正常渲染：UTF-8 中文保留、控制字符压空格、含坐标与置信度。 */
    np_ocr_line_t lines[3];
    memset(lines, 0, sizeof lines);
    /* "中文abc" 的 UTF-8 字节（八进制转义，避免 MSVC 负婪 \x）。 */
    memcpy(lines[0].text, "\344\270\255\346\226\207abc", 9 + 1);
    lines[0].text[9] = '\0';
    lines[0].conf = 0.98f; lines[0].x = 10; lines[0].y = 20;
    lines[0].w = 100; lines[0].h = 30;
    memcpy(lines[1].text, "line\x01\x7f with ctrl", 15 + 1);
    lines[1].conf = 0.90f; lines[1].x = 0; lines[1].y = 60;
    lines[1].w = 80; lines[1].h = 24;
    memcpy(lines[2].text, "", 1);
    lines[2].conf = 0.50f;

    CHECK(np_ocr_render_note(lines, 3, buf, sizeof buf));
    CHECK(strstr(buf, "3 行") != NULL);
    CHECK(strstr(buf, "\344\270\255\346\226\207abc") != NULL);   /* 中文完好 */
    CHECK(strstr(buf, "line   with ctrl") != NULL);   /* 0x01/0x7F 压空格（3 空格） */
    CHECK(strstr(buf, "(10,20 100x30)") != NULL);
    CHECK(strstr(buf, "0.98") != NULL);

    /* 负参数。 */
    CHECK(!np_ocr_render_note(NULL, -1, buf, sizeof buf));
    CHECK(!np_ocr_render_note(NULL, 2, buf, sizeof buf));   /* n>0 但 lines 空 */
    CHECK(!np_ocr_render_note(lines, 2, NULL, sizeof buf));
    return 0;
}

static int test_recognize_arg_validation(void)
{
    /* 引擎缺失路径下的参数校验（先于后端检查）。 */
    np_ocr_line_t out[2];
    int n = -1;
    CHECK(np_ocr_recognize_rgba(NULL, NULL, 0, 0, out, 2, &n)
          == NP_OCR_ERR_ARG);
    CHECK(n == 0);
    return 0;
}

int main(void)
{
    if (test_status_names()) return 1;
    if (test_open_arg_validation()) return 1;
    if (test_open_backend_missing()) return 1;
    if (test_render_note()) return 1;
    if (test_recognize_arg_validation()) return 1;
    printf("test_ocr: ALL PASSED (%d checks)\n", g_checks);
    return 0;
}
