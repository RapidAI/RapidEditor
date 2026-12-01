/* np_mmv_backend.h — D1 视觉分析的默认注入式后端（stb_image，纯函数）。
 *
 * 只负责把已经通过指纹/头部校验的文件字节解成 RGBA，不读路径、不写盘、
 * 不联网。PNG/JPEG/BMP/GIF/TGA 由内置静态 stb 实现支持；WebP 不在 stb
 * 支持范围内，明确返回 false（UI 侧按「后端降级」提示，不假装成功）。
 */
#ifndef NP_MMV_BACKEND_H
#define NP_MMV_BACKEND_H

#include <stdbool.h>
#include <stddef.h>

#include "np_mmv.h"

#ifdef __cplusplus
extern "C" {
#endif

bool np_mmv_stb_decode(const unsigned char *bytes, size_t len,
                       int want_w, int want_h,
                       unsigned char *rgba, size_t rgba_cap,
                       int *out_w, int *out_h, void *user);

#ifdef __cplusplus
}
#endif
#endif /* NP_MMV_BACKEND_H */
