/* np_skillsearch.h — S1: X3 Skill/MCP 自动搜索的「搜索源路由」补齐模块。
 *
 * 背景（核实过、不重复造轮子）：
 *   - np_skillmgr 已实现"验包+安装注册"，并定义了 np_skill_search_hit_t
 *     记录结构，但**无任何函数产出该结构**（头注释明示"搜索源路由由上层完成"）；
 *   - np_searchprofile 已有注入式 fetch/secret 回调与 JSON 路径解析；
 *   - np_gapdetect 已有能力缺口信号 np_gd_signal_t；
 *   - np_net 已有通用 GET，但本模块**不硬链网络**，transport 由注入回调提供。
 *
 * 本模块只补缺失的一环：能力缺口 → 查询词 → 多源路由（优先级+fallback）
 * → 解析远端命中 → np_skill_search_hit_t（含 sha256/score）→ 审计摘要。
 * 下载、验包、安装仍由 np_skillmgr / np_toolinstall 完成，本模块不重复实现。
 *
 * 边界与红线：
 *   - UI-free 纯 C99，无网络库、不 spawn、不写文件；
 *   - 域名白名单为空 → 拒绝该源（fail-closed）；命中无 sha256 → 拒绝该命中
 *     （对齐 np_skillmgr.h:14 "manifest 必须声明 sha256 才允许安装"）；
 *   - 所有文本段禁止 '|' ';' 与控制字符（单行配置保留字）；
 *   - 查询词只保留安全字符并 URL 编码；回调为空 → 不联网，返回 NO_TRANSPORT。
 */
#ifndef NP_SKILLSEARCH_H
#define NP_SKILLSEARCH_H

#include <stdbool.h>
#include <stddef.h>

#include "np_gapdetect.h"
#include "np_searchprofile.h"
#include "np_skillmgr.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NP_X3_SOURCE_MAX    8
#define NP_X3_HITS_MAX      16
#define NP_X3_QUERY_CAP     160
#define NP_X3_AUDIT_CAP     512
#define NP_X3_SAVE_CAP      4096

enum {
    NP_X3_SRC_SKILLHUB   = 1,
    NP_X3_SRC_GITHUB     = 2,
    NP_X3_SRC_ENTERPRISE = 3,
    NP_X3_SRC_CUSTOM     = 4
};

typedef enum {
    NP_X3_OK = 0,
    NP_X3_ERR_CONFIG,
    NP_X3_ERR_QUERY,
    NP_X3_ERR_NO_TRANSPORT,
    NP_X3_ERR_SOURCE,
    NP_X3_ERR_PARSE,
    NP_X3_ERR_BLOCKED,
    NP_X3_ERR_FULL
} np_x3_status_t;

const char *np_x3_status_name(np_x3_status_t s);

typedef struct {
    char name[48];          /* "skillhub" / "github" / "enterprise-mirror" / 自定义 */
    int  kind;              /* NP_X3_SRC_* */
    char endpoint[512];     /* URL 模板，必须含 {query} */
    char domain_allow[512]; /* 逗号分隔的允许域名后缀；空 = 全拒绝 */
    char auth_ref[128];     /* 密钥引用（如 env:TOKEN），"-" 表示无 */
    bool enabled;
    int  priority;          /* 0..100，大者优先 */
    int  timeout_sec;       /* 1..30 */
} np_x3_source_t;

typedef struct {
    int n;
    np_x3_source_t it[NP_X3_SOURCE_MAX];
} np_x3_sources_t;

typedef struct {
    char query[NP_X3_QUERY_CAP];        /* URL 编码后的查询词 */
    int  order_n;                       /* 按优先级排序的源数 */
    char order[NP_X3_SOURCE_MAX][48];   /* 源名顺序（fallback 链） */
} np_x3_route_t;

typedef struct {
    char source[48];        /* 实际产出命中的源 */
    char query[NP_X3_QUERY_CAP];
    char url[512];          /* 最后一次请求 URL（供审计） */
    int  attempts;          /* 尝试源数 */
    int  rejected;          /* 被域名/哈希门禁拒绝的命中数 */
    int  hits;              /* 产出命中数 */
    int  status;            /* 最后一轮 fetch 的 HTTP 状态（0=未知） */
} np_x3_audit_t;

/* 内置 3 个源：skillhub（示例 endpoint，需用户配置真实地址）、github
 * （公开搜索 API，默认禁用以免无凭据调用）、enterprise-mirror（默认禁用）。
 * 全部 domain_allow 为空 → 必须显式配置才允许联网。 */
void np_x3_sources_init(np_x3_sources_t *ss);

/* 增/改源。校验：名字/端点非空、endpoint 含 {query}、无保留字、
 * 域名白名单非空、priority 0..100、timeout 1..30；满员拒绝。 */
bool np_x3_source_add(np_x3_sources_t *ss, const np_x3_source_t *src);
bool np_x3_source_set_enabled(np_x3_sources_t *ss, const char *name, bool on);
const np_x3_source_t *np_x3_source_get(const np_x3_sources_t *ss, const char *name);

/* 由缺口信号生成查询词与优先级路由（纯本地，不联网）。 */
bool np_x3_route(const np_x3_sources_t *ss, const np_gd_signal_t *sig,
                 np_x3_route_t *out);

/* 执行搜索：按 route 顺序尝试每个启用源，首个产出有效命中即停止；
 * fetch 返回堆 buffer（调用方 free，本模块负责释放）；resolve 可为 NULL。
 * hits 为调用方缓冲；out_total 接收远端报告总数（可为 NULL）。
 * 拒绝路径不触碰 hits 与 audit。 */
np_x3_status_t np_x3_search(const np_x3_sources_t *ss,
                            const np_gd_signal_t *sig,
                            np_sp_fetch_fn fetch, np_sp_secret_fn resolve,
                            void *user, np_skill_search_hit_t *hits, int cap,
                            int *out_total, np_x3_audit_t *audit);

/* 审计摘要文本（候选，供人读）。缓冲不足整条拒绝。 */
bool np_x3_audit_render(const np_x3_audit_t *a, char *out, size_t cap);

/* 以下三个是 np_x3_search 内部使用的同一套门禁原语，公开给真实 API 适配层
 * 复用，避免适配器另写一份 URL/域名/哈希解析而产生语义漂移。 */
/* 域名白名单（逗号分隔后缀；空 = 全拒绝）。 */
bool np_x3_host_allowed(const char *allow, const char *url);
/* 用已编码的查询词填充 URL 模板（必须含 {query}）。 */
bool np_x3_build_url(const np_x3_source_t *s, const char *q,
                     char *out, size_t cap);
/* 在 JSON 的 items/results 数组中解析命中；无 sha256/域名不符者计入 rejected。 */
int np_x3_parse_hits(const char *json, size_t len, const np_x3_source_t *s,
                     const char *q, np_x3_audit_t *a,
                     np_skill_search_hit_t *hits, int cap);
void np_x3_sort_hits(np_skill_search_hit_t *h, int n);

/* 单行源配置：name|kind|endpoint|domain_allow|auth_ref|enabled|priority|timeout
 * 多个源用 ';' 分隔。config.ini x3src 键；任一源非法整体拒绝。 */
bool np_x3_sources_save(const np_x3_sources_t *ss, char *out, size_t cap);
bool np_x3_sources_load(np_x3_sources_t *ss, const char *s);

#ifdef __cplusplus
}
#endif
#endif /* NP_SKILLSEARCH_H */
