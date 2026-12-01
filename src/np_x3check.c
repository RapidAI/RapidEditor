/* np_x3check.c - X3 search-source configuration checklist.
 *
 * Pure local string/range logic over np_x3_source_t.  The only cross-module
 * gates are np_x3_host_allowed and np_sp_looks_like_secret - the same ones
 * the search path enforces - so a passing report is a real precondition,
 * not a parallel opinion.  See np_x3check.h for the boundary. */
#include "np_x3check.h"

#include <stdio.h>
#include <string.h>

static void put(np_x3c_report_t *r, const char *item, np_x3c_sev_t sev,
                const char *detail)
{
    np_x3c_item_t *it;
    if (r->n >= NP_X3C_ITEMS_MAX) return;
    it = &r->items[r->n++];
    snprintf(it->item, sizeof it->item, "%s", item);
    it->sev = sev;
    it->ok = (sev == NP_X3C_PASS);
    snprintf(it->detail, sizeof it->detail, "%s", detail);
    /* WARN means "works, but fix it" - only BLOCK blocks readiness. */
    if (sev == NP_X3C_BLOCK) r->ready = false;
}

const char *np_x3c_sev_name(np_x3c_sev_t s)
{
    switch (s) {
    case NP_X3C_PASS:  return "PASS";
    case NP_X3C_WARN:  return "WARN";
    case NP_X3C_BLOCK: return "BLOCK";
    default:           return "?";
    }
}

/* scheme://host[:port]/... -> host (no port).  Rejects anything with
 * whitespace/control chars or a missing scheme/host. */
static bool url_host(const char *url, char *host, size_t cap)
{
    const char *p, *end;
    size_t n;
    if (!url || !host || cap == 0) return false;
    if (strncmp(url, "http://", 7) == 0)        p = url + 7;
    else if (strncmp(url, "https://", 8) == 0)  p = url + 8;
    else return false;
    end = p;
    while (*end && *end != '/' && *end != '?' && *end != '#') end++;
    n = (size_t)(end - p);
    /* strip :port */
    {
        const char *colon = memchr(p, ':', n);
        if (colon) n = (size_t)(colon - p);
    }
    if (n == 0 || n >= cap) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)p[i];
        if (c < 0x20 || c == 0x7f || c == ' ' || c == '@') return false;
    }
    memcpy(host, p, n);
    host[n] = '\0';
    return true;
}

void np_x3c_check_source(const np_x3_source_t *s, np_x3c_report_t *out)
{
    char host[256];
    if (!out) return;
    memset(out, 0, sizeof *out);
    out->ready = true;
    if (!s) {
        put(out, "参数", NP_X3C_BLOCK, "源为空");
        return;
    }

    /* 1) endpoint 模板 */
    if (!s->endpoint[0]) {
        put(out, "endpoint 模板", NP_X3C_BLOCK,
            "为空。示例：https://api.example.com/search?q={query}");
    } else if (!strstr(s->endpoint, "{query}")) {
        put(out, "endpoint 模板", NP_X3C_BLOCK,
            "缺少 {query} 占位符，查询词无法注入");
    } else {
        put(out, "endpoint 模板", NP_X3C_PASS, "含 {query} 占位符");
    }

    /* 2) endpoint 地址 */
    if (!url_host(s->endpoint, host, sizeof host)) {
        if (s->endpoint[0])
            put(out, "endpoint 地址", NP_X3C_BLOCK,
                "缺少 http(s):// 或主机名非法");
    } else {
        put(out, "endpoint 地址", NP_X3C_PASS, host);
    }

    /* 3) 域名白名单同源 */
    if (!s->domain_allow[0]) {
        put(out, "域名白名单", NP_X3C_BLOCK,
            "为空 = 全部拒绝（fail-closed）。示例：api.example.com 或 "
            ".example.com（前导点=后缀匹配）");
    } else if (!host[0]) {
        put(out, "域名白名单", NP_X3C_WARN,
            "endpoint 无法解析主机，无法核对同源");
    } else if (!np_x3_host_allowed(s->domain_allow, s->endpoint)) {
        {
            char det[NP_X3C_DETAIL_CAP];
            snprintf(det, sizeof det,
                     "endpoint 主机 %s 不在白名单内，搜索必被拒；"
                     "把该域名加入 domain_allow", host);
            put(out, "域名白名单同源", NP_X3C_BLOCK, det);
        }
    } else {
        put(out, "域名白名单同源", NP_X3C_PASS, host);
    }

    /* 4) 密钥引用形态（绝不回显可疑值） */
    if (strcmp(s->auth_ref, "-") == 0) {
        put(out, "密钥引用", NP_X3C_PASS, "无凭据（-），仅适用于公开源");
    } else {
        const char *leak = NULL;
        bool prefixed = strncmp(s->auth_ref, "env:", 4) == 0 ||
                        strncmp(s->auth_ref, "keychain:", 9) == 0 ||
                        strncmp(s->auth_ref, "file:", 5) == 0;
        if (np_sp_looks_like_secret(s->auth_ref, &leak)) {
            put(out, "密钥引用", NP_X3C_BLOCK,
                "疑似明文密钥，绝不写入配置；请改用引用名，"
                "如 env:MY_SEARCH_TOKEN");
        } else if (!prefixed) {
            put(out, "密钥引用", NP_X3C_WARN,
                "建议使用 env:/keychain:/file: 前缀的引用名，"
                "如 env:MY_SEARCH_TOKEN");
        } else {
            put(out, "密钥引用", NP_X3C_PASS, "引用形态合法");
        }
    }

    /* 5) 超时与优先级 */
    if (s->timeout_sec < 1 || s->timeout_sec > 30 ||
        s->priority < 0 || s->priority > 100) {
        put(out, "超时与优先级", NP_X3C_WARN,
            "建议 timeout 1..30 秒、priority 0..100，越界值会被入库校验拒绝");
    } else {
        put(out, "超时与优先级", NP_X3C_PASS, "在 1..30 / 0..100 内");
    }

    /* 6) 启用与凭据匹配 */
    if (!s->enabled) {
        put(out, "启用状态", NP_X3C_PASS, "停用中，不参与搜索");
    } else if (strcmp(s->auth_ref, "-") != 0 && !s->auth_ref[0]) {
        put(out, "启用状态", NP_X3C_BLOCK, "启用但 auth_ref 为空");
    } else if (strcmp(s->auth_ref, "-") != 0) {
        put(out, "启用状态", NP_X3C_PASS,
            "启用源使用凭据引用，请确保运行环境可解析该引用");
    } else {
        put(out, "启用状态", NP_X3C_PASS, "启用，无凭据依赖");
    }
}

bool np_x3c_render(const np_x3c_report_t *r, char *out, size_t cap)
{
    size_t used = 0;
    if (!r || !out || cap == 0) return false;
    out[0] = '\0';
    for (int i = 0; i < r->n; i++) {
        char line[NP_X3C_ITEM_CAP + NP_X3C_DETAIL_CAP + 16];
        const char *glyph = r->items[i].ok ? "✔" :
                            (r->items[i].sev == NP_X3C_WARN ? "⚠" : "✘");
        snprintf(line, sizeof line, "%s %s — %s\n", glyph,
                 r->items[i].item, r->items[i].detail);
        if (used + strlen(line) >= cap) { out[0] = '\0'; return false; }
        memcpy(out + used, line, strlen(line));
        used += strlen(line);
    }
    out[used] = '\0';
    return true;
}
