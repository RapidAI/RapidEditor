/* np_c4timeline.h — C4: 持久化 AI 时间线（蓝图 S2/P2 · M 规模）。
 *
 * 蓝图原文：时间线 + 检查点；文本 revision 与字节快照并列记录；可搜索、
 * 可回到检查点；与草稿恢复和撤销栈联动。
 *
 * 本模块只做「时间线数据层」，与写回通道正交：
 *   - 记录点由 UI 层在 AI 专属写路径成功前调用（AI 面板 / C1 改写回填 /
 *     B3 补丁审查写回）；通用编辑（查找替换、用户输入）不记录。
 *   - 每条记录并列两样东西：文本 revision（永远记录，永不丢）与改前全文
 *     快照（尽力而为：>NP_C4_SNAP_MAX 或写盘失败 → has_ckpt=false，诚实
 *     边界——可追溯但不可回滚）。
 *   - 快照为纯 UTF-8 文本存 config_dir/c4-checkpoints/（与草稿恢复同一
 *     风格：原文从未保存过也能恢复）；时间线元数据单行持久化进 config.ini。
 *   - 「回到检查点」是 fail-closed 的：条目无快照 / 快照文件缺失 / 长度
 *     超限 → 拒绝。回滚本身也会被 UI 记为新事件，保证可再回滚。
 *
 * UI-free 纯 C99；时钟由调用方注入；只写本地快照文件，不联网不 spawn。
 */
#ifndef NP_C4TIMELINE_H
#define NP_C4TIMELINE_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NP_C4_MAX      32                 /* 时间线条目上限（newest-first） */
#define NP_C4_SNAP_MAX (1024 * 1024)      /* 单个快照上限 1 MB */
#define NP_C4_HASH16   17                 /* SHA-256 前 16 hex + NUL */
#define NP_C4_CKPT_CAP 64                 /* 快照文件名字段容量 */

typedef struct {
    long   ts;                             /* epoch 秒（调用方注入） */
    unsigned uid;                          /* 文档 uid（回到检查点时核对） */
    char   doc_name[64];                   /* 文档短名（'|'/';' 已替换为 '/'） */
    char   source[16];                     /* "AI" / "C1" / "DIFF" / "C4" … */
    char   action[120];                    /* 动作描述（同上清洗） */
    long   rev_before;                     /* 改前文本 revision */
    long   before_len;                     /* 改前长度 */
    char   hash16[NP_C4_HASH16];           /* 改前 SHA-256 前 16 hex */
    char   ckpt[NP_C4_CKPT_CAP];           /* 快照文件名；空 = 无快照 */
} np_c4_entry_t;

typedef struct {
    int n;                                 /* 0..NP_C4_MAX，newest-first */
    np_c4_entry_t e[NP_C4_MAX];
} np_c4_timeline_t;

void np_c4_init(np_c4_timeline_t *tl);

/* 记录一条 AI 写入事件。before_text/before_len 为改前全文；若非 NULL 且
 * 长度 ≤ NP_C4_SNAP_MAX，写入 <ckpt_dir>/<自动文件名> 并记入条目；写盘
 * 失败或超限 → has_ckpt=false（记录仍成立，只是不可回滚）。
 * doc_name/action 中的 '|' 与 ';' 自动替换为 '/'（保证单行格式不被破坏）。
 * ts 由调用方注入。返回 false = 参数非法（时间线不变）。 */
bool np_c4_record(np_c4_timeline_t *tl, const char *ckpt_dir,
                  const char *doc_name, unsigned uid,
                  const char *source, const char *action,
                  long rev_before, const char *before_text, size_t before_len,
                  long ts);

/* 大小写不敏感子串搜索（doc_name/source/action 三字段）。
 * query 为 NULL/空 → 返回全部索引。返回写入 out_idx 的条数。 */
int np_c4_search(const np_c4_timeline_t *tl, const char *query,
                 int *out_idx, int cap);

/* 读取检查点全文到 out（≤ cap-1 截断保护：超限拒绝而非截断）。
 * fail-closed：条目无 ckpt / 文件缺失 / 文件大小 ≠ before_len → 拒绝。 */
bool np_c4_checkpoint_load(const np_c4_entry_t *e, const char *ckpt_dir,
                           char *out, size_t cap, size_t *out_len);

/* ---------------- 持久化（单行，存 config.ini c4tl 键） ----------------
 * 格式：ts|uid|doc|source|action|rev|len|hash|ckpt;…（';' 分条，newest-first）。
 * 段数≠9、空版本字段、非法数字、超 8?（NP_C4_MAX）条、超长串 → 整体拒绝。 */
bool np_c4_save(const np_c4_timeline_t *tl, char *out, size_t cap);
bool np_c4_load(np_c4_timeline_t *tl, const char *s);

#ifdef __cplusplus
}
#endif
#endif /* NP_C4TIMELINE_H */
