/* np_x3api.h — X3 真实搜索 API 适配层（UI-free 纯 C99）。
 *
 * np_skillsearch 负责「缺口→查询→源路由→命中门禁」，但只把 HTTP 状态和
 * 响应体当黑盒：401/403 会继续尝试别的源，429 与 5xx 被混成普通 SOURCE
 * 错误，密钥解析失败仍会发出未认证请求，超长响应体也没有上限。
 *
 * 本层补上真实 API 的传输语义，仍然**不硬链网络**：transport 与 secret
 * resolver 都由调用方注入，缺凭据 / 非 2xx / 超限 / 服务端 error 一律
 * fail-closed；命中解析复用 np_skillsearch 的同一套 URL/域名/sha256 门禁，
 * 不复制实现。
 */
#ifndef NP_X3API_H
#define NP_X3API_H

#include <stdbool.h>
#include <stddef.h>

#include "np_skillsearch.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NP_X3_API_BODY_MAX  (2 * 1024 * 1024)  /* 响应体上限 2MB */
#define NP_X3_API_ERR_CAP   256
#define NP_X3_API_SECRET_CAP 256

typedef enum {
    NP_X3_API_OK = 0,
    NP_X3_API_ERR_ARG,
    NP_X3_API_ERR_NO_TRANSPORT,
    NP_X3_API_ERR_NO_SECRET,    /* 声明了凭据但 resolve 为空/空串 */
    NP_X3_API_ERR_AUTH,         /* HTTP 401/403 */
    NP_X3_API_ERR_RATE_LIMIT,   /* HTTP 429 */
    NP_X3_API_ERR_UPSTREAM,     /* HTTP 5xx */
    NP_X3_API_ERR_HTTP,         /* 其他非 2xx（含 3xx，不自动跟随） */
    NP_X3_API_ERR_BODY_TOO_BIG,
    NP_X3_API_ERR_API_ERROR,    /* 响应体含服务端 error 字段 */
    NP_X3_API_ERR_BLOCKED,      /* 全部被域名白名单拦下 */
    NP_X3_API_ERR_SEARCH,       /* 路由/解析/命中门禁失败 */
    NP_X3_API_ERR_NO_HITS       /* HTTP 正常但无有效命中 */
} np_x3_api_status_t;

const char *np_x3_api_status_name(np_x3_api_status_t s);

typedef struct {
    np_x3_api_status_t status;
    int http_status;            /* 最后一次请求的 HTTP 状态（0 = transport 未报告） */
    int hits;                   /* 成功产出的命中数（0..NP_X3_HITS_MAX） */
    np_x3_audit_t audit;        /* 源路由审计（不含密钥） */
    char error[NP_X3_API_ERR_CAP];  /* 脱敏后的服务端错误，成功时为空 */
    char summary[NP_X3_AUDIT_CAP];  /* 人读摘要 */
} np_x3_api_result_t;

/* 执行真实 API 搜索。transport/resolve 必须注入；auth_ref 为 "-" 的源不解析
 * 凭据，其余源必须拿到非空密钥，否则跳过且记 ERR_NO_SECRET。成功时写入
 * hits 与 out；失败不触碰 hits，out 仍给出具体状态与审计。 */
np_x3_api_status_t np_x3_api_search(const np_x3_sources_t *ss,
                                     const np_gd_signal_t *sig,
                                     np_sp_fetch_fn transport,
                                     np_sp_secret_fn resolve,
                                     void *user,
                                     np_skill_search_hit_t *hits, int cap,
                                     np_x3_api_result_t *out);

#ifdef __cplusplus
}
#endif
#endif /* NP_X3API_H */
