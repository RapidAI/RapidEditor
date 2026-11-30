/* np_r7ext.c — R7: 深度分析器扩展（实现）.
 *
 * 纯 C99 / UI-free / 只读。作为 DC1 桥接层的扩展项：后端描述 + 能力协商 +
 * 外部符号/伪代码导入格式解析。不 spawn、不联网、不硬链工具、不改字节。
 */
#include "np_r7ext.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- 小工具 ---- */
static void scpy(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    snprintf(dst, cap, "%s", src);
}

static void appendf(char *buf, size_t cap, size_t *used, const char *fmt, ...)
{
    va_list ap;
    int n;
    if (!buf || cap == 0 || !used || !fmt) return;
    if (*used >= cap - 1) return;
    va_start(ap, fmt);
    n = vsnprintf(buf + *used, cap - *used, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n >= cap - *used) *used = cap - 1;
    else *used += (size_t)n;
}

/* 严格十六进制解析：要求非空、全为 hex 字符、endptr 到串尾。
 * 失败返回 false（fail-closed：拒绝 "garbage" 被 strtoull 误读为 0）。 */
static bool parse_hex(const char *s, uint64_t *out)
{
    char *end = NULL;
    unsigned long long v;
    if (!s || !*s || !out) return false;
    for (const char *p = s; *p; ++p) {
        if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f') ||
              (*p >= 'A' && *p <= 'F'))) return false;
    }
    v = strtoull(s, &end, 16);
    if (end == s || *end != '\0') return false;
    *out = (uint64_t)v;
    return true;
}

/* 去掉行首尾空白并剥离 \r；返回 trim 后的 buf（buf 必须与 line 不同址）。 */
static const char *trim_line(const char *line, char *buf, size_t cap)
{
    char *p;
    char *q;
    if (!line || !buf || cap == 0) return NULL;
    scpy(buf, cap, line);
    p = buf;
    while (*p == ' ' || *p == '\t') p++;
    q = buf + strlen(buf);
    while (q > p && (q[-1] == ' ' || q[-1] == '\t' || q[-1] == '\r' || q[-1] == '\n')) *--q = '\0';
    if (p != buf) memmove(buf, p, strlen(p) + 1);
    return buf;
}

static bool is_ignorable(const char *s)
{
    return !s || !*s || s[0] == '#' || s[0] == ';';
}

/* 行是否「看起来像锚点行」：以 @0x/@0X/@off: 开头。
 * 这类行若地址非法应 fail-closed 跳过，不得降级为普通正文。 */
static bool looks_like_anchor(const char *s)
{
    return s && ((s[0] == '@' && s[1] == '0' && (s[2] == 'x' || s[2] == 'X')) ||
                 strncmp(s, "@off:0x", 7) == 0 || strncmp(s, "@off:0X", 7) == 0);
}

/* ---- 状态名 / 能力名 ---- */
const char *np_r7_status_name(np_r7_status_t s)
{
    switch (s) {
    case NP_R7_OK:         return "OK";
    case NP_R7_ERR_ARG:    return "ERR_ARG";
    case NP_R7_ERR_FULL:   return "ERR_FULL";
    case NP_R7_ERR_NOBACKEND: return "ERR_NOBACKEND";
    case NP_R7_ERR_NOMATCH:   return "ERR_NOMATCH";
    }
    return "?";
}

const char *np_r7_cap_name(uint32_t cap)
{
    switch (cap) {
    case NP_R7_CAP_PSEUDOCODE: return "pseudocode";
    case NP_R7_CAP_SYMBOLS:    return "symbols";
    case NP_R7_CAP_IMPORTS:    return "imports";
    case NP_R7_CAP_DEBUG:      return "debug";
    case NP_R7_CAP_OFFSETMAP:  return "offsetmap";
    case NP_R7_CAP_ARCH_LOONG: return "loongarch";
    case NP_R7_CAP_LOCALONLY:  return "local-only";
    }
    return "?";
}

int np_r7_caps_text(uint32_t caps, char *out, size_t cap)
{
    static const uint32_t all[] = {
        NP_R7_CAP_PSEUDOCODE, NP_R7_CAP_SYMBOLS, NP_R7_CAP_IMPORTS,
        NP_R7_CAP_DEBUG, NP_R7_CAP_OFFSETMAP, NP_R7_CAP_ARCH_LOONG,
        NP_R7_CAP_LOCALONLY
    };
    size_t used = 0;
    int i;
    if (!out || cap == 0) return -1;
    out[0] = '\0';
    for (i = 0; i < (int)(sizeof all / sizeof all[0]); i++) {
        if (!(caps & all[i])) continue;
        if (used) appendf(out, cap, &used, " ");
        appendf(out, cap, &used, "%s", np_r7_cap_name(all[i]));
    }
    if (!used) { scpy(out, cap, "(none)"); return (int)strlen(out); }
    return (int)used;
}

/* ---- 1) 后端注册 ---- */
void np_r7_registry_init(np_r7_registry_t *reg)
{
    if (!reg) return;
    memset(reg, 0, sizeof(*reg));
}

np_r7_status_t np_r7_register(np_r7_registry_t *reg, const char *name,
                              np_dc_backend_t backend, uint32_t caps,
                              const char *version, int conf, const char *note)
{
    int i;
    if (!reg || !name || !*name) return NP_R7_ERR_ARG;
    if (conf < 0) conf = 0;
    if (conf > 100) conf = 100;
    /* 按 name 去重：已存在则更新描述（能力协商以最新注册为准） */
    for (i = 0; i < reg->n; i++) {
        if (strcmp(reg->items[i].name, name) == 0) {
            reg->items[i].backend = backend;
            reg->items[i].caps = caps;
            scpy(reg->items[i].version, sizeof reg->items[i].version, version ? version : "");
            reg->items[i].conf = conf;
            scpy(reg->items[i].note, sizeof reg->items[i].note, note ? note : "");
            return NP_R7_OK;
        }
    }
    if (reg->n >= NP_R7_MAX_BACKENDS) return NP_R7_ERR_FULL;
    i = reg->n++;
    memset(&reg->items[i], 0, sizeof reg->items[i]);
    scpy(reg->items[i].name, sizeof reg->items[i].name, name);
    reg->items[i].backend = backend;
    reg->items[i].caps = caps;
    scpy(reg->items[i].version, sizeof reg->items[i].version, version ? version : "");
    reg->items[i].conf = conf;
    scpy(reg->items[i].note, sizeof reg->items[i].note, note ? note : "");
    return NP_R7_OK;
}

/* ---- 2) 能力协商 ---- */
np_r7_status_t np_r7_negotiate(const np_r7_registry_t *reg, uint32_t required,
                               np_r7_negotiation_t *out)
{
    int i, best = -1, best_cover = -1, best_conf = -1;
    if (!out) return NP_R7_ERR_ARG;
    memset(out, 0, sizeof(*out));
    out->chosen_index = -1;
    out->required = required;
    if (!reg || reg->n <= 0) return NP_R7_ERR_NOBACKEND;

    for (i = 0; i < reg->n; i++) {
        uint32_t cover = required & reg->items[i].caps;
        int ncover = 0;
        uint32_t m = cover;
        while (m) { ncover++; m &= m - 1; }
        /* 覆盖数优先，其次基准置信度；同分保留先注册者（稳定） */
        if (ncover > best_cover || (ncover == best_cover && reg->items[i].conf > best_conf)) {
            best = i;
            best_cover = ncover;
            best_conf = reg->items[i].conf;
        }
    }
    if (best < 0 || best_cover <= 0) return NP_R7_ERR_NOMATCH;

    out->chosen_index = best;
    out->matched = required & reg->items[best].caps;
    out->missing = required & ~out->matched;
    out->conf = reg->items[best].conf;
    out->ok = (out->missing == 0);
    return NP_R7_OK;
}

np_dc_backend_t np_r7_dc_backend_for(const np_r7_registry_t *reg,
                                     const np_r7_negotiation_t *neg)
{
    if (!reg || !neg || neg->chosen_index < 0 || neg->chosen_index >= reg->n)
        return NP_DC_CUSTOM;
    return reg->items[neg->chosen_index].backend;
}

/* ---- 3) 导入格式解析 ---- */

/* 函数名合法性：首字符须为字母/下划线/点/$；其余字符不得含空白与 < > : 等
 * 反汇编注释标记（避免把 "0x2004 <g_counter>:" 误当函数头）。 */
static bool valid_func_name(const char *name)
{
    const char *p;
    if (!name || !*name) return false;
    if (!((name[0] >= 'a' && name[0] <= 'z') ||
          (name[0] >= 'A' && name[0] <= 'Z') ||
          name[0] == '_' || name[0] == '.' || name[0] == '$')) return false;
    for (p = name + 1; *p; ++p) {
        if (*p == '<' || *p == '>' || *p == ':' || *p == ' ' || *p == '\t') return false;
    }
    return true;
}

/* 解析函数头行，成功返回 true 并填 name/addr。
 * 支持：func NAME @0xADDR / 0xADDR NAME。 */
static bool parse_func_header(const char *line, char *name, size_t name_cap, uint64_t *addr)
{
    char tmp[NP_R7_MAX_LINE];
    const char *s = trim_line(line, tmp, sizeof tmp);
    char addr_s[64];
    if (!s) return false;

    if (strncmp(s, "func ", 5) == 0) {
        const char *p = s + 5;
        const char *at;
        size_t n = 0;
        while (*p && *p != ' ' && *p != '\t' && n + 1 < name_cap) { name[n++] = *p++; }
        name[n] = '\0';
        if (!valid_func_name(name)) return false;
        at = strstr(p, "@0x");
        if (!at) at = strstr(p, "@0X");
        if (!at || !parse_hex(at + 3, addr)) return false;
        return true;
    }
    /* 0xADDR NAME */
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        const char *p = s + 2;
        const char *q;
        size_t n = 0;
        while (*p && *p != ' ' && *p != '\t') p++;
        if (p == s + 2) return false;
        scpy(addr_s, sizeof addr_s, s + 2);
        addr_s[(size_t)(p - (s + 2))] = '\0';
        if (!parse_hex(addr_s, addr)) return false;
        q = p;
        while (*q == ' ' || *q == '\t') q++;
        while (*q && *q != ' ' && *q != '\t' && n + 1 < name_cap) { name[n++] = *q++; }
        name[n] = '\0';
        return valid_func_name(name);
    }
    return false;
}

/* 解析伪代码行的锚点前缀，成功返回 true 并填 offset 与正文起点。
 * 支持 @0xOFF / @off:0xOFF。 */
static bool parse_line_anchor(const char *line, size_t *off, const char **body)
{
    const char *p = line;
    uint64_t v;
    if (!p || !off || !body) return false;
    if (p[0] == '@' && (p[1] == '0') && (p[2] == 'x' || p[2] == 'X')) {
        const char *q = p + 3;
        char num[32];
        size_t n = 0;
        while (*q && *q != ' ' && *q != '\t' && n + 1 < sizeof num) { num[n++] = *q++; }
        num[n] = '\0';
        if (!parse_hex(num, &v)) return false;
        *off = (size_t)v;
        while (*q == ' ' || *q == '\t') q++;
        *body = q;
        return true;
    }
    if (strncmp(p, "@off:0x", 7) == 0 || strncmp(p, "@off:0X", 7) == 0) {
        const char *q = p + 7;
        char num[32];
        size_t n = 0;
        while (*q && *q != ' ' && *q != '\t' && n + 1 < sizeof num) { num[n++] = *q++; }
        num[n] = '\0';
        if (!parse_hex(num, &v)) return false;
        *off = (size_t)v;
        while (*q == ' ' || *q == '\t') q++;
        *body = q;
        return true;
    }
    return false;
}

np_r7_status_t np_r7_import(const char *text, const char *backend_name,
                            const char *source, np_r7_result_t *out)
{
    const char *cur = text;
    int cur_func = -1;
    if (!out) return NP_R7_ERR_ARG;
    memset(out, 0, sizeof(*out));
    scpy(out->backend, sizeof out->backend, backend_name ? backend_name : "(unknown)");
    scpy(out->source, sizeof out->source, source ? source : "(current)");
    out->candidate = true;
    scpy(out->note, sizeof out->note,
         "候选·待确认；导入文本由外部工具本地产出，R7 不 spawn/不联网；"
         "语义与命名需人工确认，回写二进制必须走 DC8/A3 Patch Job。");

    if (!text || !*text) return NP_R7_ERR_ARG;

    while (*cur) {
        char raw[NP_R7_MAX_LINE];
        char trimmed[NP_R7_MAX_LINE];
        const char *nl = strchr(cur, '\n');
        size_t len = nl ? (size_t)(nl - cur) : strlen(cur);
        const char *s;
        if (len >= sizeof raw) len = sizeof raw - 1;
        memcpy(raw, cur, len);
        raw[len] = '\0';
        cur = nl ? nl + 1 : cur + strlen(cur);

        s = trim_line(raw, trimmed, sizeof trimmed);
        if (is_ignorable(s)) continue;

        /* 先试函数头 */
        {
            char fname[NP_R7_MAX_NAME];
            uint64_t faddr = 0;
            if (parse_func_header(s, fname, sizeof fname, &faddr)) {
                if (out->nfuncs >= NP_R7_MAX_FUNCS) {
                    out->truncated = true;
                    out->nskipped++;
                    continue;
                }
                {
                    np_r7_func_t *f = &out->funcs[out->nfuncs++];
                    memset(f, 0, sizeof(*f));
                    scpy(f->name, sizeof f->name, fname);
                    f->addr = faddr;
                    cur_func = out->nfuncs - 1;
                }
                continue;
            }
        }

        /* 伪代码行（无当前函数则跳过，fail-closed） */
        if (cur_func < 0) { out->nskipped++; continue; }
        {
            np_r7_func_t *f = &out->funcs[cur_func];
            size_t off = SIZE_MAX;
            const char *body = s;
            char clean[NP_R7_MAX_LINE];
            bool anchored = parse_line_anchor(s, &off, &body);
            /* 看起来是锚点但地址非法 -> fail-closed 跳过；锚点后无正文也跳过 */
            if (looks_like_anchor(s) && !anchored) { out->nskipped++; continue; }
            if (anchored && !*body) { out->nskipped++; continue; }
            np_dc_sanitize(anchored ? body : s, clean, sizeof clean);
            if (!clean[0]) { out->nskipped++; continue; }
            if (f->nlines >= NP_R7_MAX_LINES) {
                f->truncated = true;
                out->nskipped++;
                continue;
            }
            {
                np_r7_line_t *ln = &f->lines[f->nlines++];
                ln->offset = off;
                ln->addr = f->addr;
                scpy(ln->text, sizeof ln->text, clean);
                out->nlines_total++;
            }
        }
    }
    return NP_R7_OK;
}

/* ---- 查找 ---- */
const np_r7_func_t *np_r7_func_for_addr(const np_r7_result_t *r, uint64_t addr)
{
    int i;
    if (!r) return NULL;
    for (i = 0; i < r->nfuncs && i < NP_R7_MAX_FUNCS; i++) {
        if (r->funcs[i].addr == addr) return &r->funcs[i];
    }
    return NULL;
}

const np_r7_func_t *np_r7_func_for_name(const np_r7_result_t *r, const char *name)
{
    int i;
    if (!r || !name || !*name) return NULL;
    for (i = 0; i < r->nfuncs && i < NP_R7_MAX_FUNCS; i++) {
        if (strcmp(r->funcs[i].name, name) == 0) return &r->funcs[i];
    }
    return NULL;
}

/* ---- 上下文 / 报告 ---- */
int np_r7_build_context(const np_r7_registry_t *reg,
                        const np_r7_negotiation_t *neg,
                        const np_r7_result_t *r, char *out, size_t cap)
{
    size_t used = 0;
    int i;
    if (!out || cap == 0) return -1;
    out[0] = '\0';
    appendf(out, cap, &used, "R7 后端扩展与导入上下文（无二进制字节）\n");
    if (reg && neg && neg->chosen_index >= 0 && neg->chosen_index < reg->n) {
        char caps_s[256];
        const np_r7_backend_t *b = &reg->items[neg->chosen_index];
        np_r7_caps_text(neg->matched, caps_s, sizeof caps_s);
        appendf(out, cap, &used, "选中后端：%s（%s，置信度 %d）\n",
                b->name, np_dc_backend_name(b->backend), b->conf);
        appendf(out, cap, &used, "已匹配能力：%s\n", caps_s);
        if (neg->missing) {
            np_r7_caps_text(neg->missing, caps_s, sizeof caps_s);
            appendf(out, cap, &used, "缺失能力（fail-closed）：%s\n", caps_s);
        }
    } else {
        appendf(out, cap, &used, "能力协商：未选中后端\n");
    }
    if (r) {
        appendf(out, cap, &used, "导入来源：%s / 后端 %s · 函数 %d · 行 %d · 跳过 %d\n",
                r->source, r->backend, r->nfuncs, r->nlines_total, r->nskipped);
        for (i = 0; i < r->nfuncs && i < NP_R7_MAX_FUNCS; i++) {
            const np_r7_func_t *f = &r->funcs[i];
            appendf(out, cap, &used, "- 0x%llX %s（%d 行%s）\n",
                    (unsigned long long)f->addr, f->name, f->nlines,
                    f->truncated ? "，已截断" : "");
        }
    }
    return (int)used;
}

int np_r7_render(const np_r7_registry_t *reg, const np_r7_negotiation_t *neg,
                 const np_r7_result_t *r, char *out, size_t cap)
{
    size_t used = 0;
    int i, j;
    if (!out || cap == 0) return -1;
    out[0] = '\0';
    appendf(out, cap, &used, "# R7 深度分析器扩展报告\n\n");
    appendf(out, cap, &used, "> 候选·待确认 · 与 DC1 共用桥接层 · 不 spawn / 不联网 / 只读\n\n");

    appendf(out, cap, &used, "## 已注册后端\n\n");
    if (!reg || reg->n <= 0) {
        appendf(out, cap, &used, "- （无）\n");
    } else {
        for (i = 0; i < reg->n && i < NP_R7_MAX_BACKENDS; i++) {
            char caps_s[256];
            const np_r7_backend_t *b = &reg->items[i];
            np_r7_caps_text(b->caps, caps_s, sizeof caps_s);
            appendf(out, cap, &used, "- **%s** — %s · 能力 `%s` · 置信度 %d%s%s\n",
                    b->name, np_dc_backend_name(b->backend), caps_s, b->conf,
                    b->version[0] ? " · 版本 " : "",
                    b->version[0] ? b->version : "");
            if (b->note[0]) appendf(out, cap, &used, "  - %s\n", b->note);
        }
    }
    appendf(out, cap, &used, "\n## 能力协商\n\n");
    if (!neg || neg->chosen_index < 0) {
        appendf(out, cap, &used, "- 未选中后端（fail-closed）\n");
    } else {
        char need[256], got[256], miss[256];
        np_r7_caps_text(neg->required, need, sizeof need);
        np_r7_caps_text(neg->matched, got, sizeof got);
        np_r7_caps_text(neg->missing, miss, sizeof miss);
        appendf(out, cap, &used, "- 所需：`%s`\n- 覆盖：`%s`\n- 缺失：`%s`\n- 结论：%s\n",
                need, got, miss, neg->ok ? "满足" : "未完全满足（fail-closed）");
    }

    appendf(out, cap, &used, "\n## 导入结果\n\n");
    if (!r) {
        appendf(out, cap, &used, "- （无）\n");
    } else {
        appendf(out, cap, &used, "- 来源：%s · 产出后端：%s\n", r->source, r->backend);
        appendf(out, cap, &used, "- 函数 %d · 伪代码行 %d · 跳过 %d%s\n",
                r->nfuncs, r->nlines_total, r->nskipped, r->truncated ? " · 已截断" : "");
        for (i = 0; i < r->nfuncs && i < NP_R7_MAX_FUNCS; i++) {
            const np_r7_func_t *f = &r->funcs[i];
            appendf(out, cap, &used, "\n### 0x%llX %s\n\n",
                    (unsigned long long)f->addr, f->name);
            for (j = 0; j < f->nlines && j < NP_R7_MAX_LINES; j++) {
                const np_r7_line_t *ln = &f->lines[j];
                if (ln->offset != SIZE_MAX)
                    appendf(out, cap, &used, "- @0x%llX %s\n",
                            (unsigned long long)ln->offset, ln->text);
                else
                    appendf(out, cap, &used, "- %s\n", ln->text);
            }
            if (f->truncated) appendf(out, cap, &used, "- （伪代码行已截断）\n");
        }
        appendf(out, cap, &used, "\n> %s\n", r->note);
    }
    return (int)used;
}
