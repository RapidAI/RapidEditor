/* np_mmv.h — D1 多模态视觉后端联调：UI-free 视觉分析核心（纯 C99）。
 *
 * 在 np_multimodal「图像头部元数据 + provenance」之上再走一步：把清单里的
 * 真实图像文件读回内存，校验指纹与头宽高后交给注入式解码后端，得到 RGBA，
 * 再生成**启发式像素摘要**（8x8 亮度网格 + 平均 RGB + 暗/亮/高饱和格计数）
 * 和候选视觉上下文卡。
 *
 * 边界与红线：
 *   - 核心不依赖 CUI / stb / SDL，不解码像素、不联网、不 spawn、不写盘；
 *   - 解码后端由调用方注入，只能拿到文件字节与调用方提供的 RGBA 缓冲；
 *   - 文件字节重新计算 SHA-256 前 16 hex，必须与清单项指纹一致；
 *   - np_mm_detect 重新解析头部，格式/宽高必须与清单项一致；
 *   - 像素总数上限 NP_MMV_PIXEL_MAX，防「小文件大画布」内存放大；
 *   - 解码返回的宽高必须与头部一致；任一不符 fail-closed，out 全部清零；
 *   - 摘要是像素统计，不是 OCR / 语义理解；卡内显式声明该边界。
 */
#ifndef NP_MMV_H
#define NP_MMV_H

#include <stdbool.h>
#include <stddef.h>

#include "np_multimodal.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NP_MMV_GRID       8
#define NP_MMV_CELLS      (NP_MMV_GRID * NP_MMV_GRID)
#define NP_MMV_PIXEL_MAX  16000000u          /* 16 MP → 64 MB RGBA 上限 */
#define NP_MMV_SIG_CAP    (NP_MMV_GRID * (NP_MMV_GRID + 1) + 2)
#define NP_MMV_CARD_CAP   4096

typedef enum {
    NP_MMV_OK = 0,
    NP_MMV_ERR_ARG,          /* 参数/索引/后端缺失 */
    NP_MMV_ERR_READ,         /* 文件不可读、过大或读取不完整 */
    NP_MMV_ERR_FP,           /* 文件字节指纹与清单项不一致 */
    NP_MMV_ERR_HEADER,       /* 头部格式/宽高与清单项不一致 */
    NP_MMV_ERR_TOO_LARGE,    /* 像素数超过上限 */
    NP_MMV_ERR_DECODE,       /* 注入式后端解码失败 */
    NP_MMV_ERR_DIMS,         /* 后端返回的宽高与头部不一致 */
    NP_MMV_ERR_CARD          /* 上下文卡缓冲不足 */
} np_mmv_status_t;

/* 注入式解码后端：bytes/len 是已通过指纹与头部校验的原始文件字节；
 * rgba 为调用方缓冲（容量 rgba_cap = want_w*want_h*4）。后端必须写满
 * want_w*want_h 个 RGBA 像素并通过 out_w/out_h 回填实际尺寸；失败返回 false。
 * 后端不得读路径、不得写盘、不得联网。 */
typedef bool (*np_mmv_decode_fn)(const unsigned char *bytes, size_t len,
                                 int want_w, int want_h,
                                 unsigned char *rgba, size_t rgba_cap,
                                 int *out_w, int *out_h, void *user);

typedef struct {
    np_mmv_status_t status;
    char path[NP_MM_PATH_CAP];
    char name[NP_MM_NAME_CAP];
    char hash16[NP_MM_HASH16];
    int  fmt;
    int  w, h;
    long len;
    unsigned char lum[NP_MMV_CELLS];   /* 8x8，行优先，0..255 */
    unsigned char avg[3];              /* 平均 RGB（按 cell 等权） */
    int  dark, light, saturated;       /* 三个计数的范围均为 0..64 */
    char sig[NP_MMV_SIG_CAP];          /* 8 行 × 8 字符，换行分隔 */
    char card[NP_MMV_CARD_CAP];        /* 已渲染的候选视觉上下文卡 */
} np_mmv_result_t;

const char *np_mmv_status_name(np_mmv_status_t st);

/* 分析清单中第 idx 项。成功返回 true 且 out->status == NP_MMV_OK；
 * 任何失败返回 false 且 out 全零（status 为具体错误码）。 */
bool np_mmv_analyze_file(const np_mm_list_t *ml, int idx,
                         np_mmv_decode_fn dec, void *user,
                         np_mmv_result_t *out);

/* 从成功结果渲染候选卡。note 中的控制字符会被压成空格；
 * cap 不足或结果未成功 → false，不写半截文本。 */
bool np_mmv_render_card(const np_mmv_result_t *r, const char *note,
                        char *out, size_t cap);

#ifdef __cplusplus
}
#endif
#endif /* NP_MMV_H */
