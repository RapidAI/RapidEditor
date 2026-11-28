/* np_dc2.c — DC2: AI 函数级高级源码生成（实现）.
 * 纯 C99、UI-free；内置签名模板 + 注入式 AI 后端，输出统一「候选源码+offset」。
 */
#include "np_dc2.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- 工具 ---------- */
static void fscpy(char *dst, size_t cap, const char *src)
{
    size_t i = 0;
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    while (i + 1 < cap && src[i]) { dst[i] = src[i]; i++; }
    dst[i] = '\0';
}

static bool appendf(char *out, size_t cap, size_t *used, const char *fmt, ...)
{
    va_list ap;
    int n;
    if (*used >= cap) return false;
    va_start(ap, fmt);
    n = vsnprintf(out + *used, cap - *used, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= cap - *used) return false;
    *used += (size_t)n;
    return true;
}

const char *np_dc2_status_name(np_dc2_status_t s)
{
    switch (s) {
    case NP_DC2_OK: return "OK";
    case NP_DC2_ERR_ARG: return "ARG";
    case NP_DC2_ERR_FULL: return "FULL";
    case NP_DC2_ERR_BACKEND: return "BACKEND";
    case NP_DC2_ERR_UNSUPPORTED: return "UNSUPPORTED";
    }
    return "?";
}

const char *np_dc2_lang_name(np_dc2_lang_t lang)
{
    switch (lang) {
    case NP_DC2_C: return "C";
    case NP_DC2_CPP: return "C++";
    case NP_DC2_RUST: return "Rust";
    case NP_DC2_PSEUDO: return "pseudo-code";
    }
    return "?";
}

/* ---------- 清洗（复用 DC1：控制字符/DEL 剥离 + 有界截断） ---------- */
void np_dc2_sanitize(const char *in, char *out, size_t cap)
{
    np_dc_sanitize(in, out, cap);
}

/* DC1 结果中按虚拟地址反查文件偏移（SIZE_MAX=未找到） */
static size_t offset_for_addr(const np_dc_result_t *dc, uint64_t addr)
{
    int i;
    if (!dc) return (size_t)-1;
    for (i = 0; i < dc->nlines; i++)
        if (dc->lines[i].addr == addr) return dc->lines[i].offset;
    return (size_t)-1;
}

/* DC1 结果中按文件偏移反查虚拟地址（未找到返回 0） */
static uint64_t addr_for_offset(const np_dc_result_t *dc, size_t off)
{
    int i;
    if (!dc) return 0;
    for (i = 0; i < dc->nlines; i++)
        if (dc->lines[i].offset == off) return dc->lines[i].addr;
    return 0;
}

/* 解析行内锚点：@off:0xHEX → offset；@0xHEX → 虚拟地址再反查 offset。
 * 无锚点返回 offset=SIZE_MAX、addr=0；不猜测。 */
static void parse_anchor(const char *line, const np_dc_result_t *dc,
                         size_t *off, uint64_t *addr)
{
    const char *p;
    char *end;
    unsigned long long v;
    *off = (size_t)-1;
    *addr = 0;
    if (!line) return;
    p = strstr(line, "@off:0x");
    if (p) {
        v = strtoull(p + 7, &end, 16);
        if (end > p + 7) {
            *off = (size_t)v;
            *addr = addr_for_offset(dc, *off);
        }
        return;
    }
    p = strstr(line, "@0x");
    if (p) {
        v = strtoull(p + 3, &end, 16);
        if (end > p + 3) {
            *addr = (uint64_t)v;
            *off = offset_for_addr(dc, *addr);
        }
    }
}

/* 添加候选源码行（结果 + code 文本），行数上限守卫 */
static bool add_line(np_dc2_result_t *r, size_t offset, uint64_t addr,
                     const char *text)
{
    np_dc2_line_t *ln;
    if (r->nlines >= NP_DC2_MAX_LINES) return false;
    ln = &r->lines[r->nlines++];
    memset(ln, 0, sizeof(*ln));
    ln->line_no = r->nlines;
    ln->offset = offset;
    ln->addr = addr;
    fscpy(ln->text, sizeof(ln->text), text);
    return true;
}

/* 目标语言的函数签名骨架（仅签名模板化，函数体仍为 DC1 伪代码） */
static void signature(np_dc2_lang_t lang, const char *name, char *out, size_t cap)
{
    switch (lang) {
    case NP_DC2_C:      (void)snprintf(out, cap, "int %s(void) {", name); break;
    case NP_DC2_CPP:    (void)snprintf(out, cap, "auto %s() -> int {", name); break;
    case NP_DC2_RUST:   (void)snprintf(out, cap, "fn %s() -> i32 {", name); break;
    case NP_DC2_PSEUDO: (void)snprintf(out, cap, "%s() {", name); break;
    default:            (void)snprintf(out, cap, "%s() {", name); break;
    }
}

/* ---------- 上下文包 ---------- */
int np_dc2_build_context(const np_dc_result_t *dc, const np_cfg_graph_t *g,
                         char *out, size_t cap)
{
    size_t u = 0;
    int i, found = 0;
    if (!dc || !out || cap < 128) return -1;

    if (!appendf(out, cap, &u,
        "【候选·待确认】AI 函数级源码生成上下文（本地生成，不上传二进制）\n"
        "来源：%s · 函数：%s @0x%llx · DC1 后端：%s\n",
        dc->source, dc->func_name, (unsigned long long)dc->func_addr,
        np_dc_backend_name(dc->backend))) return -1;

    if (g) {
        for (i = 0; i < g->nfuncs; i++) {
            const np_cfg_func_t *f = &g->funcs[i];
            if (!strcmp(f->name, dc->func_name) || f->start_addr == dc->func_addr) {
                if (!appendf(out, cap, &u,
                    "CFG：%zu 指令 / %d 基本块 / 边界置信度 %d\n",
                    f->end_insn - f->start_insn + 1, f->nblocks, f->conf)) return -1;
                found = 1;
                break;
            }
        }
    }
    if (!found) {
        if (!appendf(out, cap, &u, "CFG：未提供对应函数摘要\n")) return -1;
    }

    if (!appendf(out, cap, &u,
        "\n【DC1 伪代码候选（逐行带虚拟地址与文件偏移）】\n")) return -1;
    for (i = 0; i < dc->nlines; i++) {
        const np_dc_line_t *ln = &dc->lines[i];
        if (!appendf(out, cap, &u, "L%d @0x%llx @off:0x%llx | %s\n",
            ln->line_no, (unsigned long long)ln->addr,
            (unsigned long long)ln->offset, ln->text)) return -1;
    }

    if (!appendf(out, cap, &u,
        "\n【输出要求】\n"
        "1. 生成候选高级源码（C/C++/Rust/伪代码），逐行可用 @0x虚拟地址 或 "
        "@off:0x文件偏移 声明锚点以绑定指令；无锚点的行不做映射。\n"
        "2. 只依据上面的伪代码与 CFG 摘要，不得臆造未出现的符号/行为。\n"
        "3. 所有输出均为候选·待确认；不得声称与原始二进制等价（等价性由 DC5 判定）。\n"
        "4. 不覆盖原文件、不写回二进制。\n")) return -1;
    return (int)u;
}

/* ---------- 内置模板生成 ---------- */
np_dc2_status_t np_dc2_generate_builtin(const np_dc_result_t *dc,
                                        np_dc2_lang_t lang,
                                        const char *source,
                                        np_dc2_result_t *out)
{
    size_t u = 0;
    int i;
    char sig[256];
    if (!dc || !out) return NP_DC2_ERR_ARG;
    if (lang < NP_DC2_C || lang > NP_DC2_PSEUDO)
        return NP_DC2_ERR_UNSUPPORTED;
    memset(out, 0, sizeof(*out));
    out->lang = lang;
    out->candidate = true;
    out->from_ai = false;
    out->func_addr = dc->func_addr;
    fscpy(out->func_name, sizeof(out->func_name), dc->func_name);
    fscpy(out->source, sizeof(out->source), source ? source : dc->source);
    out->conf = dc->conf > 60 ? 60 : dc->conf;  /* 保守：仅签名模板化 */

    if (!appendf(out->code, sizeof(out->code), &u,
        "// 候选·待确认 · AI 函数级源码生成（内置模板，非高级语言翻译）\n"
        "// 来源：%s · 函数：%s @0x%llx · 语言：%s · 置信度 %d\n"
        "// 说明：仅函数签名按语言模板化，函数体仍为 DC1 伪代码；"
        "未经 DC5 等价验证\n\n",
        out->source, out->func_name, (unsigned long long)dc->func_addr,
        np_dc2_lang_name(lang), out->conf)) return NP_DC2_ERR_FULL;

    signature(lang, out->func_name, sig, sizeof(sig));
    if (!appendf(out->code, sizeof(out->code), &u, "%s\n", sig))
        return NP_DC2_ERR_FULL;

    for (i = 0; i < dc->nlines && i < NP_DC2_MAX_LINES; i++) {
        char clean[NP_DC2_MAX_LINE];
        np_dc2_sanitize(dc->lines[i].text, clean, sizeof(clean));
        if (!add_line(out, dc->lines[i].offset, dc->lines[i].addr, clean))
            return NP_DC2_ERR_FULL;
        if (!appendf(out->code, sizeof(out->code), &u, "    /* 0x%llx */ %s\n",
                     (unsigned long long)dc->lines[i].addr, clean))
            return NP_DC2_ERR_FULL;
    }
    if (!appendf(out->code, sizeof(out->code), &u, "}\n"))
        return NP_DC2_ERR_FULL;
    return NP_DC2_OK;
}

/* ---------- 注入 AI 后端生成 ---------- */
np_dc2_status_t np_dc2_generate_external(const np_dc_result_t *dc,
                                         np_dc2_lang_t lang,
                                         np_dc2_generate_fn fn, void *user,
                                         const char *source,
                                         np_dc2_result_t *out)
{
    char raw[NP_DC2_MAX_CODE];
    char ctx[NP_DC2_MAX_CTX];
    size_t u = 0;
    char *cur;
    if (!dc || !fn || !out) return NP_DC2_ERR_ARG;
    if (lang < NP_DC2_C || lang > NP_DC2_PSEUDO)
        return NP_DC2_ERR_UNSUPPORTED;
    memset(out, 0, sizeof(*out));

    if (np_dc2_build_context(dc, NULL, ctx, sizeof(ctx)) < 0)
        return NP_DC2_ERR_FULL;
    raw[0] = '\0';
    if (!fn(ctx, lang, raw, sizeof(raw), user) || !raw[0])
        return NP_DC2_ERR_BACKEND;

    out->lang = lang;
    out->candidate = true;
    out->from_ai = true;
    out->func_addr = dc->func_addr;
    fscpy(out->func_name, sizeof(out->func_name), dc->func_name);
    fscpy(out->source, sizeof(out->source), source ? source : dc->source);
    out->conf = 50;  /* 外部输出未经 DC5 验证，保守置信度 */

    if (!appendf(out->code, sizeof(out->code), &u,
        "// 候选·待确认 · AI 函数级源码生成（注入后端，未经 DC5 等价验证）\n"
        "// 来源：%s · 函数：%s @0x%llx · 语言：%s · 置信度 50\n\n",
        out->source, out->func_name, (unsigned long long)dc->func_addr,
        np_dc2_lang_name(lang))) return NP_DC2_ERR_FULL;

    cur = raw;
    while (*cur) {
        char clean[NP_DC2_MAX_LINE];
        char *nl = strchr(cur, '\n');
        size_t off;
        uint64_t addr;
        if (nl) *nl = '\0';
        np_dc2_sanitize(cur, clean, sizeof(clean));
        parse_anchor(clean, dc, &off, &addr);
        if (!add_line(out, off, addr, clean)) return NP_DC2_ERR_FULL;
        if (!appendf(out->code, sizeof(out->code), &u, "%s\n", clean))
            return NP_DC2_ERR_FULL;
        if (!nl) break;
        cur = nl + 1;
    }
    return NP_DC2_OK;
}

/* ---------- 查询 ---------- */
int np_dc2_line_for_offset(const np_dc2_result_t *r, size_t offset)
{
    int i;
    if (!r) return -1;
    for (i = 0; i < r->nlines; i++)
        if (r->lines[i].offset == offset) return r->lines[i].line_no;
    return -1;
}

size_t np_dc2_offset_for_line(const np_dc2_result_t *r, int line_no)
{
    if (!r || line_no < 1 || line_no > r->nlines) return (size_t)-1;
    return r->lines[line_no - 1].offset;
}

/* ---------- 渲染 ---------- */
int np_dc2_render(const np_dc2_result_t *r, char *out, size_t cap)
{
    size_t u = 0;
    int i;
    if (!r || !out || cap < 128) return -1;
    if (!appendf(out, cap, &u, "# 候选源码 · %s\n\n", r->func_name)) return -1;
    if (!appendf(out, cap, &u,
        "- 语言：%s · 来源：%s @0x%llx\n"
        "- 置信度 %d/100 · %s · 生成方式：%s\n\n",
        np_dc2_lang_name(r->lang), r->source,
        (unsigned long long)r->func_addr, r->conf,
        r->candidate ? "候选·待确认" : "（未标注）",
        r->from_ai ? "注入 AI 后端" : "内置签名模板")) return -1;
    if (!appendf(out, cap, &u, "## 候选源码（逐行 offset 映射）\n\n")) return -1;
    for (i = 0; i < r->nlines; i++) {
        const np_dc2_line_t *ln = &r->lines[i];
        if (ln->offset == (size_t)-1) {
            if (!appendf(out, cap, &u, "%3d | n/a     | %s\n",
                ln->line_no, ln->text)) return -1;
        } else if (!appendf(out, cap, &u, "%3d | 0x%llx | %s\n",
                ln->line_no, (unsigned long long)ln->offset, ln->text)) return -1;
    }
    if (!appendf(out, cap, &u,
        "\n> 所有输出均为候选·待确认，未覆盖原文件、未写回二进制；"
        "未经 DC5 等价验证不得标为等价。\n")) return -1;
    return (int)u;
}
