/* np_x3api.c — X3 真实搜索 API 适配层。见 np_x3api.h。 */
#include "np_x3api.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "np_searchprofile.h"

const char *np_x3_api_status_name(np_x3_api_status_t s)
{
    switch (s) {
    case NP_X3_API_OK:              return "成功";
    case NP_X3_API_ERR_ARG:         return "参数错误";
    case NP_X3_API_ERR_NO_TRANSPORT:return "无传输后端";
    case NP_X3_API_ERR_NO_SECRET:   return "缺少凭据";
    case NP_X3_API_ERR_AUTH:        return "认证失败";
    case NP_X3_API_ERR_RATE_LIMIT:  return "触发限速";
    case NP_X3_API_ERR_UPSTREAM:    return "上游故障";
    case NP_X3_API_ERR_HTTP:        return "HTTP 错误";
    case NP_X3_API_ERR_BODY_TOO_BIG:return "响应体超限";
    case NP_X3_API_ERR_API_ERROR:   return "服务端返回错误";
    case NP_X3_API_ERR_BLOCKED:     return "域名白名单拒绝";
    case NP_X3_API_ERR_SEARCH:      return "路由或解析失败";
    case NP_X3_API_ERR_NO_HITS:     return "无有效命中";
    default:                        return "未知状态";
    }
}

/* 非 2xx 全部拒绝；3xx 不自动跟随（重定向目标可能绕过域名白名单）。 */
static np_x3_api_status_t map_http(int st)
{
    if (st == 0 || (st >= 200 && st < 300)) return NP_X3_API_OK;
    if (st == 401 || st == 403) return NP_X3_API_ERR_AUTH;
    if (st == 429) return NP_X3_API_ERR_RATE_LIMIT;
    if (st >= 500 && st < 600) return NP_X3_API_ERR_UPSTREAM;
    return NP_X3_API_ERR_HTTP;
}

/* 服务端可能把请求头里的 token 原样回显；显式抹掉再交给通用脱敏。 */
static void scrub_secret(const char *src, const char *secret,
                         char *out, size_t cap)
{
    size_t j = 0;
    size_t slen = secret ? strlen(secret) : 0;
    const char *p = src;
    if (!src || !cap) return;
    while (*p && j + 1 < cap) {
        if (slen && strstr(p, secret) == p) {
            if (j + 3 >= cap) break;
            out[j++] = '*'; out[j++] = '*'; out[j++] = '*';
            p += slen;
        } else {
            out[j++] = *p++;
        }
    }
    out[j] = '\0';
}

/* 只认顶层 error 字段，避免把成功响应里的普通 "message" 误判为错误。 */
static bool api_error_text(const char *json, size_t len, const char *secret,
                           char *out, size_t cap)
{
    size_t st = 0, ln = 0;
    char raw[NP_X3_API_ERR_CAP], scrubbed[NP_X3_API_ERR_CAP];
    bool got = false;

    if (!np_sp_json_slice(json, len, "error", &st, &ln)) return false;
    if (st >= len || ln == 0) return false;
    if (json[st] == '{') {
        got = np_sp_json_string(json, st, ln, "message", raw, sizeof raw) ||
              np_sp_json_string(json, st, ln, "error", raw, sizeof raw) ||
              np_sp_json_string(json, st, ln, "detail", raw, sizeof raw);
        if (!got) {
            snprintf(raw, sizeof raw, "服务端 error 对象");
            got = true;
        }
    } else if (json[st] == '"') {
        got = np_sp_json_string(json, st, ln, "", raw, sizeof raw);
    } else {
        snprintf(raw, sizeof raw, "服务端 error 字段");
        got = true;
    }
    if (!got) return false;
    scrub_secret(raw, secret, scrubbed, sizeof scrubbed);
    np_sp_redact(scrubbed, out, cap);
    return true;
}

np_x3_api_status_t np_x3_api_search(const np_x3_sources_t *ss,
                                     const np_gd_signal_t *sig,
                                     np_sp_fetch_fn transport,
                                     np_sp_secret_fn resolve,
                                     void *user,
                                     np_skill_search_hit_t *hits, int cap,
                                     np_x3_api_result_t *out)
{
    np_x3_route_t route;
    np_x3_audit_t a;
    np_skill_search_hit_t *tmp = NULL;
    np_x3_api_status_t st = NP_X3_API_ERR_SEARCH, worst = NP_X3_API_ERR_SEARCH;
    int got = 0, oi, tmp_cap;

    if (!out) return NP_X3_API_ERR_ARG;
    memset(out, 0, sizeof *out);
    memset(&a, 0, sizeof a);
    if (!ss || !sig || !hits || cap <= 0) {
        out->status = NP_X3_API_ERR_ARG;
        return out->status;
    }
    if (!transport) {
        out->status = NP_X3_API_ERR_NO_TRANSPORT;
        return out->status;
    }
    if (!np_x3_route(ss, sig, &route)) {
        out->status = NP_X3_API_ERR_SEARCH;
        return out->status;
    }
    memcpy(a.query, route.query, strlen(route.query) + 1);
    tmp_cap = cap < NP_X3_HITS_MAX ? cap : NP_X3_HITS_MAX;
    tmp = (np_skill_search_hit_t *)malloc(
        (size_t)tmp_cap * sizeof(np_skill_search_hit_t));
    if (!tmp) {
        out->status = NP_X3_API_ERR_ARG;
        return out->status;
    }

    for (oi = 0; oi < route.order_n; oi++) {
        const np_x3_source_t *s = np_x3_source_get(ss, route.order[oi]);
        char url[512], secret[NP_X3_API_SECRET_CAP];
        const char *key = NULL;
        char *json;
        int status = 0, n;
        size_t len;
        np_x3_api_status_t hs;

        if (!s || !s->enabled) continue;
        if (!np_x3_build_url(s, route.query, url, sizeof url)) continue;
        if (!np_x3_host_allowed(s->domain_allow, url)) {
            a.rejected++;
            continue;
        }
        memcpy(a.source, s->name, strlen(s->name) + 1);
        memcpy(a.url, url, strlen(url) + 1);
        secret[0] = '\0';

        if (strcmp(s->auth_ref, "-") != 0) {
            if (!resolve) {
                snprintf(out->error, sizeof out->error, "%s 需要密钥解析器",
                         s->name);
                worst = NP_X3_API_ERR_NO_SECRET;
                continue;
            }
            key = resolve(s->auth_ref, user);
            if (!key || !*key) {
                snprintf(out->error, sizeof out->error, "%s 的凭据为空", s->name);
                worst = NP_X3_API_ERR_NO_SECRET;
                continue;
            }
            if (snprintf(secret, sizeof secret, "Bearer %s", key) >=
                (int)sizeof secret) {
                memset(secret, 0, sizeof secret);
                snprintf(out->error, sizeof out->error, "%s 的凭据过长", s->name);
                worst = NP_X3_API_ERR_NO_SECRET;
                continue;
            }
        }

        a.attempts++;                 /* 只统计真正发出的请求 */
        json = transport(url, "GET", secret[0] ? secret : NULL,
                         s->timeout_sec, user, &status);
        memset(secret, 0, sizeof secret);     /* 明文密钥不留在栈上 */
        out->http_status = status;
        hs = map_http(status);
        if (hs != NP_X3_API_OK) {
            free(json);
            snprintf(out->error, sizeof out->error, "%s HTTP %d", s->name,
                     status);
            worst = hs;
            continue;
        }
        if (!json) {
            snprintf(out->error, sizeof out->error, "%s 无响应体", s->name);
            worst = NP_X3_API_ERR_SEARCH;
            continue;
        }
        len = strlen(json);
        if (len > NP_X3_API_BODY_MAX) {
            free(json);
            snprintf(out->error, sizeof out->error, "%s 响应体 %lu 字节超限",
                     s->name, (unsigned long)len);
            worst = NP_X3_API_ERR_BODY_TOO_BIG;
            continue;
        }
        if (api_error_text(json, len, key, out->error, sizeof out->error)) {
            free(json);
            worst = NP_X3_API_ERR_API_ERROR;
            continue;
        }
        n = np_x3_parse_hits(json, len, s, route.query, &a, tmp, tmp_cap);
        free(json);
        if (n > 0) {
            memcpy(hits, tmp, sizeof(np_skill_search_hit_t) * (size_t)n);
            np_x3_sort_hits(hits, n);
            got = n;
            st = NP_X3_API_OK;
            break;
        }
        if (worst == NP_X3_API_ERR_SEARCH) worst = NP_X3_API_ERR_NO_HITS;
    }

    free(tmp);
    a.hits = got;
    out->audit = a;
    if (got > 0) {
        out->status = NP_X3_API_OK;
        out->error[0] = '\0';          /* 成功时不留前序源的失败原因 */
    }
    else if (a.attempts == 0 && a.rejected > 0 &&
             worst == NP_X3_API_ERR_SEARCH) {
        /* BLOCKED 只在「没有任何源级真实错误、纯被域名门禁拦下」时成立。
         * 默认启用的内置占位源（skillhub，空白名单）也会贡献 rejected，
         * 若不检查 worst，真实源的错误（如缺凭据）会被误标成 BLOCKED。 */
        out->status = NP_X3_API_ERR_BLOCKED;
        snprintf(out->error, sizeof out->error, "全部源被域名白名单拦下");
    } else if (worst == NP_X3_API_ERR_SEARCH) {
        out->status = NP_X3_API_ERR_SEARCH;
    } else {
        out->status = worst;
    }
    out->hits = got;
    (void)np_x3_audit_render(&out->audit, out->summary, sizeof out->summary);
    return out->status;
}
