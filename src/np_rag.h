#ifndef NP_RAG_H
#define NP_RAG_H

/*
 * np_rag.h - D2: 项目级 RAG（检索增强）探索实现。S3 探索池，蓝图原则：
 *   「只在真实样本验证后转正；RAG 需同时支持行级与偏移级引用」。
 *
 * 本地内容级索引 + 检索：
 *   - 扫描根目录下白名单扩展名的文本文件（递归，深度/数量/大小受限，
 *     排除 .git / build* / node_modules / vendor 等）；
 *   - 按行分块（块内记录 1-based 行区间 + 字节偏移/长度 —— 蓝图要求的
 *     行级与偏移级双引用）；
 *   - 检索：查询分词后对每块做大小写不敏感计分，返回 top-K 候选，
 *     每个候选带 score + 双引用 + snippet（provenance）。
 *
 * 边界（诚实降级）：
 *   - 文件 > NP_RAG_FILE_MAX 或含 NUL（疑似二进制）→ 跳过并计数；
 *   - 索引为内存态，不持久化（探索池；转正时再做快照与失效跟踪）；
 *   - 只读：不写任何被索引文件；不联网；不 spawn。
 *
 * UI-free 纯 C99。大结构（数 MB）调用方须放静态/全局存储，避免 MSVC
 * 1MB 栈限制（0xC00000FD）。
 */
#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>
#include <stdbool.h>

#define NP_RAG_MAX_FILES   256     /* 最多索引文件数 */
#define NP_RAG_MAX_BLOCKS  2048    /* 最多内容块数 */
#define NP_RAG_BLOCK_CAP   1536    /* 单块文本上限（字节，含 NUL） */
#define NP_RAG_FILE_MAX    (512u * 1024u)  /* 单文件索引上限 */
#define NP_RAG_PATH_CAP    260
#define NP_RAG_MAX_QUERY   128
#define NP_RAG_MAX_RESULTS 8
#define NP_RAG_SNIPPET_CAP 160
#define NP_RAG_MAX_DEPTH   6       /* 目录递归深度上限 */

typedef struct np_rag_block {
    char   file[NP_RAG_PATH_CAP];
    int    line_start;             /* 1-based，含 */
    int    line_end;               /* 1-based，含 */
    size_t byte_off;               /* 块首字节偏移（文件内） */
    size_t byte_len;               /* 块字节长度（不含 NUL） */
    char   text[NP_RAG_BLOCK_CAP];
} np_rag_block_t;

typedef struct np_rag_index {
    int  nblocks;
    int  nfiles;                   /* 成功索引的文件数 */
    int  nskipped;                 /* 跳过数（过大/疑似二进制/IO 失败） */
    char root[NP_RAG_PATH_CAP];
    char error[128];
    np_rag_block_t b[NP_RAG_MAX_BLOCKS];
} np_rag_index_t;

typedef struct np_rag_hit {
    int    block;                  /* 索引内块下标 */
    char   file[NP_RAG_PATH_CAP];
    int    line_start, line_end;   /* 行级引用 */
    size_t byte_off, byte_len;     /* 偏移级引用 */
    unsigned score;
    char   snippet[NP_RAG_SNIPPET_CAP];
} np_rag_hit_t;

/* 初始化：root 为项目根（空串拒绝）。不扫描。 */
bool np_rag_init(np_rag_index_t *idx, const char *root);

/* 扫描 + 分块。重入安全（先清空）。返回是否完成（受限于上限时
 * 仍返回 true，但 idx->nskipped > 0 或块数触顶；IO 根本不可达才 false）。 */
bool np_rag_build(np_rag_index_t *idx);

/* 检索：query 分词（非字母数字/中文段切分，ASCII 小写化），对每块
 * 大小写不敏感计分，top-K 降序填入 out。返回候选数（0 = 无命中）。
 * query 为空/全空白 → 返回 0。 */
size_t np_rag_search(const np_rag_index_t *idx, const char *query,
                     np_rag_hit_t *out, size_t cap);

/* 双引用格式化（蓝图：行级与偏移级并列）：
 *   np_rag_ref_line  → "file:ls-le"（单行时 "file:ls"）
 *   np_rag_ref_byte  → "file@off+len"
 * 失败（参数空/容量不足）返回 false，out[0]='\0'。 */
bool np_rag_ref_line(const np_rag_hit_t *hit, char *out, size_t cap);
bool np_rag_ref_byte(const np_rag_hit_t *hit, char *out, size_t cap);

/* 白名单扩展名判定（.c/.h/.cpp/.hpp/.md/.txt/.py/.js/.ts/.json/.ini/
 * .yml/.yaml/.cmake/.rs/.go/.java；不区分大小写）。 */
bool np_rag_ext_allowed(const char *path);

#ifdef __cplusplus
}
#endif
#endif /* NP_RAG_H */
