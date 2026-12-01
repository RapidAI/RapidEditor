/* np_skillsearch.c — S1: X3 搜索源路由补齐（UI-free，纯 C99）。见头注释。 */
#include "np_skillsearch.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *np_x3_status_name(np_x3_status_t s)
{
    switch (s) {
    case NP_X3_OK:           return "OK";
    case NP_X3_ERR_CONFIG:   return "CONFIG";
    case NP_X3_ERR_QUERY:    return "QUERY";
    case NP_X3_ERR_NO_TRANSPORT: return "NO_TRANSPORT";
    case NP_X3_ERR_SOURCE:   return "SOURCE";
    case NP_X3_ERR_PARSE:    return "PARSE";
    case NP_X3_ERR_BLOCKED:  return "BLOCKED";
    case NP_X3_ERR_FULL:     return "FULL";
    default:                 return "?";
    }
}

/* ---------------------------------------------------------- 文本门禁 -- */
static bool clean_field(const char *s, size_t cap)
{
    size_t i, n;
    if (!s || !*s) return false;
    n = strlen(s);
    if (n == 0 || n >= cap) return false;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '|' || c == ';' || c < ' ' || c == 127) return false;
    }
    return true;
}

/* 内置源允许空白名单（此时 host_allowed 全拒，等于未配置不能联网）；
 * 但任何非空白名单仍须通过保留字/控制字符校验。 */
static bool clean_allow_empty(const char *s, size_t cap)
{
    return s && (!*s || clean_field(s, cap));
}

static bool source_valid(const np_x3_source_t *s)
{
    if (!s) return false;
    if (!clean_field(s->name, sizeof s->name)) return false;
    if (s->kind < NP_X3_SRC_SKILLHUB || s->kind > NP_X3_SRC_CUSTOM) return false;
    if (!clean_field(s->endpoint, sizeof s->endpoint)) return false;
    if (strstr(s->endpoint, "{query}") == NULL) return false;
    if (!clean_allow_empty(s->domain_allow, sizeof s->domain_allow)) return false;
    if (!clean_field(s->auth_ref, sizeof s->auth_ref)) return false;
    if (s->priority < 0 || s->priority > 100) return false;
    if (s->timeout_sec < 1 || s->timeout_sec > 30) return false;
    return true;
}

/* 用户新增/导入的源必须显式给出白名单，否则不许联网。 */
static bool source_valid_for_add(const np_x3_source_t *s)
{
    return source_valid(s) && clean_field(s->domain_allow,
                                           sizeof s->domain_allow);
}

void np_x3_sources_init(np_x3_sources_t *ss)
{
    np_x3_source_t s;
    if (!ss) return;
    memset(ss, 0, sizeof *ss);

    memset(&s, 0, sizeof s);
    snprintf(s.name, sizeof s.name, "skillhub");
    s.kind = NP_X3_SRC_SKILLHUB;
    snprintf(s.endpoint, sizeof s.endpoint,
             "https://skillhub.example/api/search?q={query}");
    /* 空白名单 = 必须显式配置真实域名后才允许请求（fail-closed） */
    snprintf(s.auth_ref, sizeof s.auth_ref, "-");
    s.enabled = true;
    s.priority = 60;
    s.timeout_sec = 8;
    ss->it[ss->n++] = s;

    memset(&s, 0, sizeof s);
    snprintf(s.name, sizeof s.name, "github");
    s.kind = NP_X3_SRC_GITHUB;
    snprintf(s.endpoint, sizeof s.endpoint,
             "https://api.github.com/search/code?q={query}+filename:SKILL.md");
    snprintf(s.auth_ref, sizeof s.auth_ref, "env:GITHUB_TOKEN");
    s.enabled = false;                  /* 无凭据默认不调用 */
    s.priority = 40;
    s.timeout_sec = 8;
    ss->it[ss->n++] = s;

    memset(&s, 0, sizeof s);
    snprintf(s.name, sizeof s.name, "enterprise-mirror");
    s.kind = NP_X3_SRC_ENTERPRISE;
    snprintf(s.endpoint, sizeof s.endpoint,
             "https://mirror.example/api/skills?q={query}");
    snprintf(s.auth_ref, sizeof s.auth_ref, "-");
    s.enabled = false;                  /* 企业镜像地址需配置 */
    s.priority = 80;
    s.timeout_sec = 5;
    ss->it[ss->n++] = s;
}

bool np_x3_source_add(np_x3_sources_t *ss, const np_x3_source_t *src)
{
    int i;
    if (!ss || !source_valid_for_add(src)) return false;
    for (i = 0; i < ss->n; i++)
        if (strcmp(ss->it[i].name, src->name) == 0) return false;
    if (ss->n >= NP_X3_SOURCE_MAX) return false;
    ss->it[ss->n++] = *src;
    return true;
}

bool np_x3_source_set_enabled(np_x3_sources_t *ss, const char *name, bool on)
{
    int i;
    if (!ss || !clean_field(name, 48)) return false;
    for (i = 0; i < ss->n; i++)
        if (strcmp(ss->it[i].name, name) == 0) {
            ss->it[i].enabled = on;
            return true;
        }
    return false;
}

const np_x3_source_t *np_x3_source_get(const np_x3_sources_t *ss, const char *name)
{
    int i;
    if (!ss || !name) return NULL;
    for (i = 0; i < ss->n; i++)
        if (strcmp(ss->it[i].name, name) == 0) return &ss->it[i];
    return NULL;
}

/* ---------------------------------------------------------- 查询生成 -- */
static bool token_ok(const char *s, size_t n)
{
    size_t i;
    if (n < 2 || n > 32) return false;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!(isalnum(c) || c == '_' || c == '-')) return false;
    }
    return true;
}

static bool is_stopword(const char *s, size_t n)
{
    static const char *w[] = { "the", "and", "for", "with", "from", "this",
                               "that", "how", "what", "can", "are", "skill" };
    size_t i;
    for (i = 0; i < sizeof w / sizeof w[0]; i++)
        if (strlen(w[i]) == n && memcmp(s, w[i], n) == 0) return true;
    return false;
}

/* 从 task/failure 抽英文 token，拼成 "skill <token>..."，再 URL 编码到 out。
 * 中文任务描述不产生 token → 用 failure；两者都无 → QUERY 拒绝。 */
static bool make_query(const np_gd_signal_t *sig, char *out, size_t cap)
{
    const char *fields[2];
    char plain[NP_X3_QUERY_CAP];
    size_t pn = 0, f;
    static const char prefix[] = "skill";
    const size_t prefix_len = sizeof prefix - 1;
    size_t i;

    if (!sig || !out || cap == 0) return false;
    fields[0] = sig->task;
    fields[1] = sig->failure;
    memcpy(plain, prefix, prefix_len);
    pn = prefix_len;
    for (f = 0; f < 2; f++) {
        const char *s = fields[f];
        size_t n = strlen(s);
        size_t pn_before = pn;
        for (i = 0; i < n && pn + 33 < sizeof plain;) {
            size_t j;
            unsigned char c = (unsigned char)s[i];
            if (!(isalnum(c) || c == '_' || c == '-')) { i++; continue; }
            j = i;
            while (j < n && (isalnum((unsigned char)s[j]) ||
                             s[j] == '_' || s[j] == '-')) j++;
            if (token_ok(s + i, j - i) && !is_stopword(s + i, j - i)) {
                if (pn + 1 + (j - i) >= sizeof plain) break;
                plain[pn++] = ' ';
                memcpy(plain + pn, s + i, j - i);
                pn += j - i;
            }
            i = j;
        }
        if (f == 0 && pn > pn_before) break;     /* task 已产出 token，不必看 failure */
    }
    if (pn <= sizeof prefix - 1) return false;   /* 没有任何 token */
    plain[pn] = '\0';

    i = 0;
    for (f = 0; f < pn; f++) {
        unsigned char c = (unsigned char)plain[f];
        int need;
        if (c == ' ') need = 1;
        else if (isalnum(c) || c == '_' || c == '-' || c == '.' || c == '~')
            need = 1;
        else need = 3;
        if (i + (size_t)need + 1 > cap) return false;
        if (need == 1) out[i++] = (c == ' ') ? '+' : (char)c;
        else {
            static const char hex[] = "0123456789ABCDEF";
            out[i++] = '%';
            out[i++] = hex[c >> 4];
            out[i++] = hex[c & 15];
        }
    }
    out[i] = '\0';
    return i > 0;
}

bool np_x3_route(const np_x3_sources_t *ss, const np_gd_signal_t *sig,
                 np_x3_route_t *out)
{
    int i, j, n = 0;
    char q[NP_X3_QUERY_CAP];
    if (!ss || !sig || !out) return false;
    if (ss->n < 0 || ss->n > NP_X3_SOURCE_MAX) return false;
    if (!make_query(sig, q, sizeof q)) return false;
    memset(out, 0, sizeof *out);
    memcpy(out->query, q, strlen(q) + 1);

    /* 按 priority 降序（同优先级按表序稳定），只纳入启用项。
     * 比较必须用「已排入 order 的源」的 priority，不能拿原表下标——
     * 否则禁用内置源后，低优先级的新源会被排到高优先级源前面。 */
    for (i = 0; i < ss->n; i++) {
        if (!ss->it[i].enabled) continue;
        if (!source_valid(&ss->it[i])) return false;
        j = n;
        while (j > 0) {
            const np_x3_source_t *prev =
                np_x3_source_get(ss, out->order[j - 1]);
            if (!prev || prev->priority >= ss->it[i].priority) break;
            memcpy(out->order[j], out->order[j - 1], 48);
            j--;
        }
        memcpy(out->order[j], ss->it[i].name, strlen(ss->it[i].name) + 1);
        n++;
    }
    out->order_n = n;
    return true;                 /* order_n=0 合法：无可用源 */
}

/* ---------------------------------------------------------- URL 门禁 -- */
bool np_x3_host_allowed(const char *allow, const char *url)
{
    const char *p = strstr(url, "://");
    char host[256];
    size_t n = 0;
    const char *a;

    if (!p || !*allow) return false;
    p += 3;
    while (*p && *p != '/' && *p != '?' && *p != '#' && *p != ':' &&
           n + 1 < sizeof host) {
        host[n++] = (char)tolower((unsigned char)*p);
        p++;
    }
    host[n] = '\0';
    if (!n) return false;

    a = allow;
    while (*a) {
        const char *e = strchr(a, ',');
        size_t len = e ? (size_t)(e - a) : strlen(a);
        if (len > 0 && len < sizeof host) {
            char item[256];
            size_t k;
            for (k = 0; k < len; k++)
                item[k] = (char)tolower((unsigned char)a[k]);
            item[len] = '\0';
            if (item[0] == '.') {
                size_t hl = strlen(host), il = strlen(item);
                if (hl >= il && memcmp(host + hl - il, item, il) == 0)
                    return true;
            } else if (strcmp(host, item) == 0) return true;
        }
        if (!e) break;
        a = e + 1;
    }
    return false;
}

bool np_x3_build_url(const np_x3_source_t *s, const char *q, char *out, size_t cap)
{
    const char *p = s->endpoint;
    size_t n = 0;
    while (*p) {
        const char *mark = strstr(p, "{query}");
        size_t chunk = mark ? (size_t)(mark - p) : strlen(p);
        if (n + chunk + strlen(q) + 1 > cap) return false;
        memcpy(out + n, p, chunk);
        n += chunk;
        if (!mark) break;
        memcpy(out + n, q, strlen(q));
        n += strlen(q);
        p = mark + 7;
    }
    out[n] = '\0';
    return n > 0;
}

/* ---------------------------------------------------------- 命中解析 -- */
static bool is_sha256(const char *s)
{
    size_t i;
    if (strlen(s) != 64) return false;
    for (i = 0; i < 64; i++)
        if (!isxdigit((unsigned char)s[i])) return false;
    return true;
}

static double hit_score(const char *name, const char *q, double base)
{
    char buf[128];
    size_t n = 0, i;
    double s = base;
    if (strlen(name) >= sizeof buf) return base;
    for (i = 0; i < strlen(name); i++)
        if (isalnum((unsigned char)name[i]))
            buf[n++] = (char)tolower((unsigned char)name[i]);
    buf[n] = '\0';
    for (i = 0; i < strlen(q); i += 5) {   /* '+XXX' 或单字符，粗粒度重叠 */
        char tok[8];
        size_t k = 0, j = i;
        while (j < strlen(q) && k + 1 < sizeof tok && q[j] != '+')
            tok[k++] = (char)tolower((unsigned char)q[j++]);
        tok[k] = '\0';
        if (k >= 2 && strstr(buf, tok) != NULL) s += 0.5;
    }
    return s;
}

/* 在数组区间内按大括号深度逐个取对象。np_sp_json_slice 的数字下标
 * 对越界会误报成功（回传旧 slice），故本模块不依赖它做元素定位。 */
static bool next_object(const char *json, size_t end, size_t *pos,
                        size_t *ost, size_t *olen)
{
    size_t i = *pos;
    size_t st = 0;
    int depth = 0;
    bool in_str = false;

    while (i < end) {
        char c = json[i];
        if (in_str) {
            if (c == '\\' && i + 1 < end) { i += 2; continue; }
            if (c == '"') in_str = false;
        } else if (c == '"') in_str = true;
        else if (c == '{') {
            if (depth == 0) st = i;
            depth++;
        } else if (c == '}') {
            if (depth > 0) depth--;
            if (depth == 0) {
                *ost = st;
                *olen = i + 1 - st;
                *pos = i + 1;
                return true;
            }
        }
        i++;
    }
    return false;
}

int np_x3_parse_hits(const char *json, size_t len,
                     const np_x3_source_t *s, const char *q,
                     np_x3_audit_t *a,
                     np_skill_search_hit_t *hits, int cap)
{
    static const char *arrays[] = { "items", "results" };
    size_t ai;
    int added = 0;

    for (ai = 0; ai < sizeof arrays / sizeof arrays[0] && added < cap; ai++) {
        size_t ast = 0, alen = 0, pos, end;
        if (!np_sp_json_slice(json, len, arrays[ai], &ast, &alen)) continue;
        if (ast >= len || json[ast] != '[' || alen == 0) continue;
        pos = ast + 1;
        end = ast + alen;
        while (added < cap && next_object(json, end, &pos, &ast, &alen)) {
            char name[64] = {0}, url[256] = {0}, sha[65] = {0};
            np_skill_search_hit_t h;
            (void)np_sp_json_string(json, ast, alen, "name", name, sizeof name);
            (void)np_sp_json_string(json, ast, alen, "html_url", url, sizeof url);
            if (!url[0])
                (void)np_sp_json_string(json, ast, alen, "download_url", url,
                                        sizeof url);
            (void)np_sp_json_string(json, ast, alen, "sha256", sha, sizeof sha);
            if (!sha[0])
                (void)np_sp_json_string(json, ast, alen, "sha", sha, sizeof sha);
            if (!name[0] || !url[0] || !is_sha256(sha) ||
                !np_x3_host_allowed(s->domain_allow, url)) {
                a->rejected++;                  /* 哈希/域名/字段门禁 */
                continue;
            }
            memset(&h, 0, sizeof h);
            memcpy(h.query, q, strlen(q) + 1);
            memcpy(h.source, s->name, strlen(s->name) + 1);
            memcpy(h.result_name, name, strlen(name) + 1);
            memcpy(h.result_url, url, strlen(url) + 1);
            memcpy(h.result_sha256, sha, strlen(sha) + 1);
            h.score = hit_score(name, q, s->priority == 80 ? 1.2 : 1.0);
            hits[added++] = h;
        }
    }
    return added;
}

void np_x3_sort_hits(np_skill_search_hit_t *h, int n)
{
    int i, j;
    for (i = 1; i < n; i++) {
        np_skill_search_hit_t tmp = h[i];
        for (j = i; j > 0 && h[j - 1].score < tmp.score; j--)
            h[j] = h[j - 1];
        h[j] = tmp;
    }
}

/* ---------------------------------------------------------- 搜索入口 -- */
np_x3_status_t np_x3_search(const np_x3_sources_t *ss,
                            const np_gd_signal_t *sig,
                            np_sp_fetch_fn fetch, np_sp_secret_fn resolve,
                            void *user, np_skill_search_hit_t *hits, int cap,
                            int *out_total, np_x3_audit_t *audit)
{
    np_x3_route_t route;
    np_x3_audit_t a;
    np_skill_search_hit_t tmp[NP_X3_HITS_MAX];
    int total = 0, got = 0, oi;
    np_x3_status_t st = NP_X3_ERR_SOURCE;

    if (!ss || !sig || !hits || cap <= 0) return NP_X3_ERR_CONFIG;
    if (!fetch) return NP_X3_ERR_NO_TRANSPORT;
    if (!np_x3_route(ss, sig, &route)) return NP_X3_ERR_QUERY;

    memset(&a, 0, sizeof a);
    memcpy(a.query, route.query, strlen(route.query) + 1);
    if (route.order_n == 0) return NP_X3_ERR_CONFIG;

    for (oi = 0; oi < route.order_n; oi++) {
        const np_x3_source_t *s = np_x3_source_get(ss, route.order[oi]);
        char url[512];
        const char *secret = NULL;
        int status = 0;
        char *json;
        int n;

        if (!s || !s->enabled) continue;
        if (!np_x3_build_url(s, route.query, url, sizeof url)) continue;
        if (!np_x3_host_allowed(s->domain_allow, url)) {
            a.rejected++;
            continue;                          /* 域名门禁：换下一源 */
        }
        a.attempts++;
        memcpy(a.source, s->name, strlen(s->name) + 1);
        memcpy(a.url, url, strlen(url) + 1);
        if (resolve && strcmp(s->auth_ref, "-") != 0)
            secret = resolve(s->auth_ref, user);
        json = fetch(url, "GET", secret, s->timeout_sec, user, &status);
        a.status = status;
        if (!json) { st = NP_X3_ERR_SOURCE; continue; }
        n = np_x3_parse_hits(json, strlen(json), s, route.query, &a,
                            tmp, cap < NP_X3_HITS_MAX ? cap : NP_X3_HITS_MAX);
        free(json);
        if (n > 0) {
            memcpy(hits, tmp, sizeof(np_skill_search_hit_t) * (size_t)n);
            np_x3_sort_hits(hits, n);
            got = n;
            total = n;
            st = NP_X3_OK;
            break;                             /* 首个成功源即停止 */
        }
        st = NP_X3_ERR_PARSE;
    }
    a.hits = got;
    if (got == 0 && a.attempts == 0 && a.rejected > 0)
        st = NP_X3_ERR_BLOCKED;             /* 全部被域名门禁拦下 */
    if (out_total) *out_total = total;
    if (audit) *audit = a;
    return st;
}

bool np_x3_audit_render(const np_x3_audit_t *a, char *out, size_t cap)
{
    int n;
    char tmp[NP_X3_AUDIT_CAP];
    if (!a || !out || cap == 0) return false;
    n = snprintf(tmp, sizeof tmp,
                 "源 %s | 查询 %s | 尝试 %d | 拒绝 %d | 命中 %d | 状态 %d | %s",
                 a->source[0] ? a->source : "-", a->query, a->attempts,
                 a->rejected, a->hits, a->status, a->url[0] ? a->url : "-");
    if (n <= 0 || (size_t)n >= sizeof tmp || (size_t)n >= cap) {
        out[0] = '\0';
        return false;
    }
    memcpy(out, tmp, (size_t)n + 1);
    return true;
}

/* ---------------------------------------------------------- 序列化 -- */
static bool parse_int(const char *s, int *out, int lo, int hi)
{
    int v = 0;
    if (!s || !*s) return false;
    for (; *s; s++) {
        int d;
        if (*s < '0' || *s > '9') return false;
        d = *s - '0';
        if (v > (hi - d) / 10) return false;
        v = v * 10 + d;
    }
    if (v < lo || v > hi) return false;
    *out = v;
    return true;
}

bool np_x3_sources_save(const np_x3_sources_t *ss, char *out, size_t cap)
{
    char tmp[NP_X3_SAVE_CAP];
    size_t used = 0;
    int i;
    if (!ss || !out || cap == 0 || ss->n < 0 || ss->n > NP_X3_SOURCE_MAX)
        return false;
    for (i = 0; i < ss->n; i++) {
        const np_x3_source_t *s = &ss->it[i];
        int n;
        if (!source_valid(s)) return false;
        n = snprintf(tmp + used, sizeof tmp - used,
                     "%s%s|%d|%s|%s|%s|%d|%d|%d",
                     i ? ";" : "", s->name, s->kind, s->endpoint,
                     s->domain_allow, s->auth_ref, s->enabled ? 1 : 0,
                     s->priority, s->timeout_sec);
        if (n <= 0 || (size_t)n >= sizeof tmp - used) { out[0] = '\0'; return false; }
        used += (size_t)n;
    }
    if (used == 0 || used >= cap) { out[0] = '\0'; return false; }
    memcpy(out, tmp, used + 1);
    return true;
}

bool np_x3_sources_load(np_x3_sources_t *ss, const char *s)
{
    np_x3_sources_t tmp;
    char buf[NP_X3_SAVE_CAP];
    char *p;
    int n = 0;
    size_t len;

    if (!ss || !s || !*s) return false;
    len = strlen(s);
    if (len == 0 || len >= sizeof buf) return false;
    memcpy(buf, s, len + 1);
    memset(&tmp, 0, sizeof tmp);

    p = buf;
    while (*p) {
        np_x3_source_t src;
        char *f[8];
        int nf = 0;
        char *e = strchr(p, ';');
        if (e) *e = '\0';
        if (n >= NP_X3_SOURCE_MAX) return false;
        memset(&src, 0, sizeof src);
        f[nf++] = p;
        for (char *q = p; *q; q++) {
            if (*q == '|') {
                if (nf >= 8) return false;
                *q = '\0';
                f[nf++] = q + 1;
            }
        }
        if (nf != 8) return false;
        if (strlen(f[0]) >= sizeof src.name ||
            strlen(f[2]) >= sizeof src.endpoint ||
            strlen(f[3]) >= sizeof src.domain_allow ||
            strlen(f[4]) >= sizeof src.auth_ref) return false;
        memcpy(src.name, f[0], strlen(f[0]) + 1);
        if (!parse_int(f[1], &src.kind, NP_X3_SRC_SKILLHUB,
                       NP_X3_SRC_CUSTOM)) return false;
        memcpy(src.endpoint, f[2], strlen(f[2]) + 1);
        memcpy(src.domain_allow, f[3], strlen(f[3]) + 1);
        memcpy(src.auth_ref, f[4], strlen(f[4]) + 1);
        {
            int en;
            if (!parse_int(f[5], &en, 0, 1)) return false;
            src.enabled = en != 0;
        }
        if (!parse_int(f[6], &src.priority, 0, 100) ||
            !parse_int(f[7], &src.timeout_sec, 1, 30)) return false;
        if (!source_valid(&src)) return false;
        tmp.it[n++] = src;
        if (!e) break;
        p = e + 1;
        if (!*p) return false;              /* 尾随 ';' = 空源，整体拒绝 */
    }
    if (n == 0) return false;
    tmp.n = n;
    *ss = tmp;
    return true;
}
