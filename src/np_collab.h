/* np_collab.h — D3: 协作评审（蓝图 S3 探索池 · P2 · L 规模）。
 *
 * 蓝图原文（探索池）：「协作评审」——只在真实样本验证后转正。
 *
 * 与既有 np_review（M2/B3 Patch Review，审查 AI 补丁 hunks）职责不同：
 *   - np_review 管「AI 补丁的逐 hunk 接受/拒绝」，是写回前的门；
 *   - 本模块管「人对文档的评审线程」——评论锚定到评论时刻的文档状态，
 *     可检索、可流转（待处理/已解决）、可打包共享，是评审沟通的数据层。
 *
 *   - 每条评审线程锚定「评论时刻的文档状态」：revision（永远记）与内容
 *     SHA-256 前 16 hex 指纹并列（与 C4 时间线同范式），再加行区间
 *     （1-based 含端点）与字节偏移区间 [start,end) 双引用（与 D2 RAG 同范式）。
 *   - 锚校验是三态、fail-closed 的：
 *       FRESH   指纹吻合 → 文档未变，评论可直接定位；
 *       DRIFTED 指纹不符，但当前文本字节区间内容仍与锚定摘录一致
 *               → 文档已改，评论内容仍可定位（诚实降级，绝不声称新鲜）；
 *       STALE   其余一切（参数非法 / 越界 / 摘录不符）→ 不能证明可定位。
 *   - 评论正文/作者/文档名/摘录清洗：'|' ';' → '/'、\r \n → ' '，保证
 *     单行序列化不被破坏；超长截断（描述性文本，截断无害）。
 *   - 满员拒绝新增（NP_COLLAB_MAX）：评审是用户内容，不挤掉旧评审；
 *     需先解决/删除腾位。
 *   - 导出/导入即单行序列化文本（与 config.ini d3rv 键同格式）：UI 层
 *     可复制到剪贴板或存为 .review 文件共享；导入 fail-closed——任何
 *     段数/字段/数字/长度非法即整体拒绝，绝不部分导入。
 *
 * UI-free 纯 C99；时钟由调用方注入；不写文件、不联网、不 spawn。
 */
#ifndef NP_COLLAB_H
#define NP_COLLAB_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------- 容量 -- */
#define NP_COLLAB_MAX        32    /* 评审线程上限（满员拒绝新增） */
#define NP_COLLAB_AUTHOR_CAP 32
#define NP_COLLAB_BODY_CAP   256
#define NP_COLLAB_QUOTE_CAP  96    /* 锚定摘录（选区文本前缀截断） */
#define NP_COLLAB_DOC_CAP    64
#define NP_COLLAB_HASH16     17    /* SHA-256 前 16 hex + NUL */
#define NP_COLLAB_SER_CAP    1024  /* 单线程序列化段缓冲 */
#define NP_COLLAB_SAVE_CAP   (NP_COLLAB_MAX * NP_COLLAB_SER_CAP) /* 整体导出缓冲 */

/* 线程状态。OPEN=0：零初始化即默认值。 */
enum {
    NP_COLLAB_OPEN = 0,        /* 待处理（默认） */
    NP_COLLAB_RESOLVED = 1     /* 已解决 */
};

/* 锚校验三态结论。 */
enum {
    NP_COLLAB_FRESH = 0,       /* 指纹吻合：文档未变 */
    NP_COLLAB_DRIFTED = 1,     /* 文档已改，但摘录仍可定位 */
    NP_COLLAB_STALE = 2        /* 不能证明可定位（fail-closed 兜底） */
};

typedef struct {
    long     id;               /* 线程 id（单调递增，list 维护 next_id） */
    long     ts;               /* 创建时刻（调用方注入，epoch 秒） */
    long     ts_resolved;      /* 解决时刻；0 = 未解决 */
    int      status;           /* NP_COLLAB_OPEN / NP_COLLAB_RESOLVED */
    unsigned uid;              /* 文档 uid */
    char     doc_name[NP_COLLAB_DOC_CAP];
    char     author[NP_COLLAB_AUTHOR_CAP];
    long     rev;              /* 评论时文档 content revision */
    long     len;              /* 评论时内容长度 */
    char     hash16[NP_COLLAB_HASH16];   /* 内容 SHA-256 前 16 hex */
    long     line_start;       /* 1-based 起始行（含） */
    long     line_end;         /* 1-based 结束行（含） */
    long     byte_start;       /* 字节偏移 [start,end) */
    long     byte_end;
    char     quoted[NP_COLLAB_QUOTE_CAP];  /* 锚定摘录（清洗后前缀） */
    char     body[NP_COLLAB_BODY_CAP];     /* 评论正文（清洗后） */
} np_collab_t;

typedef struct {
    int  n;                    /* 0..NP_COLLAB_MAX，newest-first（t[0] 最新） */
    long next_id;              /* 下一个待分配 id（单调递增，持久化恢复） */
    np_collab_t t[NP_COLLAB_MAX];
} np_collab_list_t;

void np_collab_init(np_collab_list_t *rl);

/* 新增评审线程。锚定信息三来源：调用方给 rev/行区间/字节区间，模块自算
 * hash16 与 quoted 摘录。fail-closed（返回 false，列表不变）：
 *   - 参数非法（空指针 / author·doc_name·body 空 / text 空或 0 长度）；
 *   - 字节区间越界（byte_start<0 / byte_end<byte_start / byte_end>len）；
 *   - 行区间非法（line_start<1 / line_end<line_start / line_end>总行数）；
 *   - 列表已满（不挤掉既有评审）。
 * out_id（可 NULL）回填新线程 id。 */
bool np_collab_add(np_collab_list_t *rl, const char *author,
                   const char *doc_name, unsigned uid, long rev,
                   const char *text, size_t text_len,
                   long line_start, long line_end,
                   long byte_start, long byte_end,
                   const char *body, long ts, long *out_id);

/* 状态流转：解决（记 ts）/ 重开（ts_resolved 归零）。按 id 查找。 */
bool np_collab_resolve(np_collab_list_t *rl, long id, long ts);
bool np_collab_reopen(np_collab_list_t *rl, long id);

/* 删除线程（腾位用）。按 id 查找。 */
bool np_collab_delete(np_collab_list_t *rl, long id);

/* 锚校验（见头注释三态）。text 为当前文档全文；参数非法 → STALE。 */
int np_collab_anchor_check(const np_collab_t *t,
                           const char *text, size_t text_len);

/* 大小写不敏感子串搜索（author/body/doc_name 三字段）。
 * query 为 NULL/空 → 返回全部索引。返回写入 out_idx 的条数。 */
int np_collab_search(const np_collab_list_t *rl, const char *query,
                     int *out_idx, int cap);

/* 统计（可 NULL 忽略）。 */
void np_collab_counts(const np_collab_list_t *rl,
                      int *open_n, int *resolved_n);

/* ---------------- 持久化 / 评审包（单行） ----------------
 * 格式（每条 16 段，';' 分条，newest-first）：
 *   id|ts|ts_resolved|status|uid|doc|author|rev|len|hash|ls|le|bs|be|quoted|body
 * hash 为 "-" 表示空。段数≠16、空关键字段、非法数字、未知状态、超长串、
 * 超 NP_COLLAB_MAX 条 → 整体拒绝。next_id 由 max(id)+1 恢复。 */
bool np_collab_save(const np_collab_list_t *rl, char *out, size_t cap);
bool np_collab_load(np_collab_list_t *rl, const char *s);

/* 枚举名（状态 / 锚校验结论）。 */
const char *np_collab_status_name(int status);
const char *np_collab_verdict_name(int verdict);

#ifdef __cplusplus
}
#endif
#endif /* NP_COLLAB_H */
