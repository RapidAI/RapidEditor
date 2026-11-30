/* np_multimodal.h — D1: 多模态上下文基础层（蓝图 S3 探索池 · P2 · L 规模）。
 *
 * 蓝图 D1–D4 探索池出口原则：「只在真实样本验证后转正」。本轮是「先搭起来」：
 * 只做**图像元数据与来源(provenance)打包**，不做图像语义理解/OCR/缩略图渲染。
 *
 * 与既有设施的关系（核实过、不重复造轮子）：
 *   - np_probe 已有格式魔数识别（PNG/JPEG/GIF/BMP），但没有宽高解析；
 *   - np_composer 已有文本/字节/格式三轨附件（上限 8），但没有图像轨；
 *   - vendor/CUI/third_party/stb_image.h 存在但 src/ 未使用；本模块只用
 *     UI-free 纯 C99 头部解析（不解码像素、不引入第三方依赖）。
 *
 * 边界与红线：
 *   - 只读文件、read-only 解析；不写回图像文件、不联网、不 spawn；
 *   - 单文件上限 12MB（防内存放大），附件上限 8（与 np_composer 对齐）；
 *   - 宽高/魔数任一非法 → 整项拒绝（fail-closed），不塞入半截元数据；
 *   - 每项并列记录路径（来源）、文件名、格式、宽高、字节数、SHA-256 前 16
 *     hex（内容指纹）——「候选 + provenance」；
 *   - 上下文卡是给人/后续视觉后端看的**候选文本**，不是模型调用；
 *   - 单行清单与 config.ini d1mm 键同格式，导入 fail-closed。
 *
 * 时钟/IO 注入：本模块的文件读取本地完成但只使用 C 标准 FILE；上下文卡的
 * 备注由调用方注入，模块不取系统时间、不猜用户意图。
 */
#ifndef NP_MULTIMODAL_H
#define NP_MULTIMODAL_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------- 容量 -- */
#define NP_MM_MAX        8                  /* 图像附件上限（对齐 np_composer） */
#define NP_MM_FILE_MAX   (12 * 1024 * 1024) /* 单文件读取上限 12MB */
#define NP_MM_PATH_CAP   512
#define NP_MM_NAME_CAP   96
#define NP_MM_HASH16     17                 /* SHA-256 前 16 hex + NUL */
#define NP_MM_DIM_MAX    100000             /* 宽高合理上界（防伪造头） */
#define NP_MM_CARD_CAP   4096               /* 上下文卡文本缓冲 */
#define NP_MM_SER_CAP    768                /* 单项序列化段缓冲 */
#define NP_MM_SAVE_CAP   (NP_MM_MAX * NP_MM_SER_CAP)

/* 识别的图像格式（0 = 未知/不支持）。 */
enum {
    NP_MM_FMT_PNG = 1,
    NP_MM_FMT_JPEG = 2,
    NP_MM_FMT_GIF = 3,
    NP_MM_FMT_BMP = 4,
    NP_MM_FMT_WEBP = 5
};

typedef struct {
    char path[NP_MM_PATH_CAP];   /* 来源路径（'|' ';' 禁止，序列化保留字） */
    char name[NP_MM_NAME_CAP];   /* 文件名（路径尾段） */
    int  fmt;                    /* NP_MM_FMT_* */
    long w, h;                   /* 像素宽高（>0 且 ≤ NP_MM_DIM_MAX） */
    long len;                    /* 文件字节数（>0 且 ≤ NP_MM_FILE_MAX） */
    char hash16[NP_MM_HASH16];   /* 内容 SHA-256 前 16 hex */
} np_mm_item_t;

typedef struct {
    int n;                       /* 0..NP_MM_MAX */
    np_mm_item_t it[NP_MM_MAX];
} np_mm_list_t;

void np_mm_init(np_mm_list_t *ml);

/* 头部识别：data 为文件前若干字节（≥ 32 字节可覆盖全部格式），len 为
 * 实际可用字节数。返回 NP_MM_FMT_*，0 = 不支持/损坏/越界；成功时回填
 * 宽高。只解析头部，不解码像素、不校验图像数据完整性。 */
int np_mm_detect(const unsigned char *data, size_t len, long *w, long *h);

/* 从磁盘读取单个图像（>NP_MM_FILE_MAX 或读取失败 → false），计算指纹并
 * 追加到清单。路径含 '|' ';' → 拒绝（单行格式保留字，Windows 路径本就
 * 不含这两个字符）；清单满 / 格式不支持 / 宽高非法 → 整体拒绝。 */
bool np_mm_add_file(np_mm_list_t *ml, const char *path);

/* 与 add_file 相同的校验与指纹，但数据来自内存（供拖放/测试使用）。
 * path 仅作来源标签，不读盘。 */
bool np_mm_add_bytes(np_mm_list_t *ml, const char *path,
                     const void *data, size_t len);

/* 按索引删除（0..n-1）。 */
bool np_mm_remove(np_mm_list_t *ml, int idx);

/* 渲染「多模态上下文卡」：候选文本 = 备注 + 每项来源/格式/宽高/长度/
 * SHA-256 前缀；任何缓冲不足 → false（不输出半截文本）。 */
bool np_mm_render_card(const np_mm_list_t *ml, const char *note,
                       char *out, size_t cap);

/* ---------------- 单行清单 / 持久化（config.ini d1mm 键） ----------------
 * 格式（每项 7 段，';' 分项）：
 *   path|name|fmt|w|h|len|hash
 * 段数≠7、空路径/名字、未知格式、非正宽高/长度、异常指纹 → 整体拒绝。 */
bool np_mm_save(const np_mm_list_t *ml, char *out, size_t cap);
bool np_mm_load(np_mm_list_t *ml, const char *s);

const char *np_mm_format_name(int fmt);

#ifdef __cplusplus
}
#endif
#endif /* NP_MULTIMODAL_H */
