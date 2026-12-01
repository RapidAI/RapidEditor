/* np_mmv_backend.c — 默认注入式解码后端。
 *
 * 这里的 stb_image 以 STB_IMAGE_STATIC 方式编译进本 TU，所有 stbi_* 都是
 * static，不会与 vendor/CUI/src/cui_image.c 里的 CUI 实例冲突。只启用
 * PNG/JPEG/BMP/GIF/TGA；WebP 明确不支持。
 */
#include "np_mmv_backend.h"

#include <limits.h>
#include <stdint.h>
#include <string.h>

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#endif
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable: 4996 4244 4456 4457 4505)
#endif

#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_BMP
#define STBI_ONLY_GIF
#define STBI_ONLY_TGA
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#include "../vendor/CUI/third_party/stb_image.h"

#if defined(_MSC_VER)
#pragma warning(pop)
#endif
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

bool np_mmv_stb_decode(const unsigned char *bytes, size_t len,
                       int want_w, int want_h,
                       unsigned char *rgba, size_t rgba_cap,
                       int *out_w, int *out_h, void *user)
{
    int iw = 0, ih = 0, comp = 0;
    (void)user;

    if (!bytes || !len || !rgba || !out_w || !out_h) return false;
    if (len > (size_t)INT_MAX) return false;
    if (want_w <= 0 || want_h <= 0) return false;
    if ((size_t)want_w > SIZE_MAX / (size_t)want_h) return false;
    if ((size_t)want_w * (size_t)want_h * 4u > rgba_cap) return false;

    /* 先用 info 检查尺寸，避免让 stb 为「头声称小图、实际大图」分配大缓冲。 */
    if (!stbi_info_from_memory(bytes, (int)len, &iw, &ih, &comp)) return false;
    if (iw != want_w || ih != want_h) return false;

    unsigned char *px = stbi_load_from_memory(bytes, (int)len, &iw, &ih,
                                              &comp, 4);
    if (!px) return false;
    if (iw != want_w || ih != want_h) { stbi_image_free(px); return false; }
    memcpy(rgba, px, (size_t)iw * (size_t)ih * 4u);
    stbi_image_free(px);
    *out_w = iw;
    *out_h = ih;
    return true;
}
