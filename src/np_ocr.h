/* np_ocr.h — D1 本地 OCR 后端：RapidOCRLite C ABI 动态加载封装（纯 C99）。
 *
 * 参考 RapidAI/RapidOCRLite 5.x（Apache-2.0）：PP-OCRv6 det/rec 引擎由
 * vendor/rapidocrlite/x64/rapidocrlite.dll 提供，模型与字典打包在
 * models/ocr/（PP-OCRv6_det_small / rec_small / 字典，同为 Apache-2.0 分发）。
 * 引擎 DLL 为可选依赖：运行时 LoadLibrary，缺失时 fail-closed 返回
 * NP_OCR_ERR_BACKEND，调用方降级为无 OCR（D1 卡显示像素摘要，不假装成功）。
 *
 * 边界与红线：
 *   - 核心不写盘、不联网、不 spawn；DLL 路径/模型路径全部由调用方传入；
 *   - 输入为解码后端产物（RGBA），模块内部转 packed RGB 后交给引擎；
 *   - 引擎结果拷贝到调用方缓冲后才释放，不存在悬垂指针；
 *   - 单行文本缓冲 NP_OCR_TEXT_CAP 截断保护；输出行数超 cap 报 ERR_CAP
 *     前仍完整写满前 cap 行（调用方可用更大缓冲重试，也可直接用截断结果）。
 */
#ifndef NP_OCR_H
#define NP_OCR_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NP_OCR_TEXT_CAP 256
#define NP_OCR_NOTE_CAP 4096
#define NP_OCR_ERRMSG_CAP 256

typedef enum {
    NP_OCR_OK = 0,
    NP_OCR_ERR_ARG,        /* 参数为空 / 尺寸非法 */
    NP_OCR_ERR_BACKEND,    /* DLL 加载失败或导出缺失 */
    NP_OCR_ERR_MODEL,      /* 引擎创建失败（模型/字典缺失或损坏） */
    NP_OCR_ERR_NOMEM,      /* RGB 转换缓冲分配失败 */
    NP_OCR_ERR_RECOGNIZE,  /* 引擎识别失败 */
    NP_OCR_ERR_CAP         /* 输出行缓冲不足（前 cap 行已写满） */
} np_ocr_status_t;

typedef struct {
    char  text[NP_OCR_TEXT_CAP];   /* UTF-8 行文本（NUL 结尾，超长截断） */
    float conf;                    /* 引擎置信度 0..1 */
    int   x, y, w, h;              /* 行外接框（原图坐标） */
} np_ocr_line_t;

typedef struct np_ocr_engine np_ocr_engine_t;

const char *np_ocr_status_name(np_ocr_status_t st);
const char *np_ocr_last_error(np_ocr_engine_t *e);   /* 引擎侧错误细节，可空 */

/* 打开引擎。dll_path 为 NULL 时依次搜索：exe 同目录、
 * exe 同目录 vendor/rapidocrlite/x64/、CWD。det/rec/dict 必须非空。
 * 任何失败返回 NULL（*err 给出具体状态）。 */
np_ocr_engine_t *np_ocr_open(const char *dll_path, const char *det,
                             const char *rec, const char *dict,
                             np_ocr_status_t *err);
void np_ocr_close(np_ocr_engine_t *e);

/* 识别 RGBA 图像（行主序，每像素 4 字节）。out 至少 cap 行。
 * 返回 NP_OCR_OK 时 *out_n 为实际行数；NP_OCR_ERR_CAP 时前 cap 行
 * 已写满且 *out_n == cap（识别本身成功，只是没地方放更多行）。 */
np_ocr_status_t np_ocr_recognize_rgba(np_ocr_engine_t *e,
                                      const unsigned char *rgba, int w, int h,
                                      np_ocr_line_t *out, int cap, int *out_n);

/* 渲染为 D1 上下文卡注释：行按置信度排序保留前 n 行，含行数统计头。
 * n==0 输出「未检出文本」。cap 不足返回 false，不写半截文本。 */
bool np_ocr_render_note(const np_ocr_line_t *lines, int n,
                        char *out, size_t ocap);

#ifdef __cplusplus
}
#endif
#endif /* NP_OCR_H */
