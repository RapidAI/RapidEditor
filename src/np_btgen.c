/* np_btgen.c — H6: AI 生成二进制模板与结构树（实现）. */
#include "np_btgen.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* ---------- 小工具（避开 MSVC C4996） ---------- */
static void scpy(char *d, size_t cap, const char *s)
{
    size_t i = 0;
    if (!d || cap == 0) return;
    if (!s) { d[0] = '\0'; return; }
    while (i + 1 < cap && s[i]) { d[i] = s[i]; i++; }
    d[i] = '\0';
}

static bool appendf(char *out, size_t cap, size_t *used,
                    const char *fmt, ...)
{
    va_list ap;
    int n;
    if (!out || !fmt || !used || *used >= cap) return false;
    va_start(ap, fmt);
    n = vsnprintf(out + *used, cap - *used, fmt, ap);
    va_end(ap);
    if (n < 0) return false;
    if ((size_t)n >= cap - *used) {
        *used = cap - 1; out[*used] = '\0'; return false;
    }
    *used += (size_t)n;
    return true;
}

/* ---------- 名称 ---------- */
const char *np_bg_status_name(np_bg_status_t s)
{
    switch (s) {
        case NP_BG_OK:          return "OK";
        case NP_BG_ERR_ARG:     return "参数错误";
        case NP_BG_ERR_FULL:    return "容量不足";
        case NP_BG_ERR_BACKEND: return "AI 后端失败";
        case NP_BG_ERR_SYNTAX:  return "模板语法不合法";
        default:                return "未知状态";
    }
}

const char *np_bg_source_name(np_bg_source_t s)
{
    switch (s) {
        case NP_BG_BUILTIN:  return "内置启发式";
        case NP_BG_EXTERNAL: return "AI 后端";
        default:             return "未知";
    }
}

const char *np_bg_endian_name(np_bg_endian_t e)
{
    switch (e) {
        case NP_BG_LITTLE:  return "小端";
        case NP_BG_BIG:     return "大端";
        case NP_BG_UNKNOWN: return "未知";
        default:            return "未知";
    }
}

/* ---------- 清洗 ---------- */
void np_bg_sanitize(const char *in, char *out, size_t cap)
{
    size_t o = 0;
    if (!out || cap == 0) return;
    if (!in) { out[0] = '\0'; return; }
    for (size_t i = 0; in[i] && o + 1 < cap; i++) {
        unsigned char c = (unsigned char)in[i];
        if (c < 0x20 && c != '\n' && c != '\r' && c != '\t') continue;
        if (c == 0x7f) continue;
        out[o++] = (char)c;
    }
    out[o] = '\0';
}

/* ---------- 上下文包 ---------- */
int np_bg_build_context(const uint8_t *data, size_t size,
                        const char *prompt, const char *source,
                        char *out, size_t cap)
{
    size_t used = 0;
    size_t i, hexn;
    if (!data || !out || cap == 0) return -1;
    if (!appendf(out, cap, &used,
        "任务：生成 010 Editor 风格的 Binary Template DSL（子集），描述下面的字节样例。\n"
        "要求：只声明字段（类型 名称;），可打印区用 char[n]/string，整数用 uint16/uint32/ubyte；"
        "首行可写 LittleEndian(); 或 BigEndian(); 声明端序；不要写 if/while/struct，"
        "保持简单线性布局。候选·待确认，默认只读。\n"))
        return -1;
    if (prompt && prompt[0] &&
        !appendf(out, cap, &used, "描述：%s\n", prompt)) return -1;
    if (!appendf(out, cap, &used, "来源：%s · 大小：%llu 字节\n样例 hex（前 256 字节）：\n",
                 source && source[0] ? source : "(未命名)",
                 (unsigned long long)size)) return -1;
    hexn = size < 256 ? size : 256;
    for (i = 0; i < hexn; i++) {
        if (!appendf(out, cap, &used, "%02X%s", data[i],
                     (i + 1) % 16 == 0 ? "\n" : " ")) return -1;
    }
    if (hexn % 16 != 0 && !appendf(out, cap, &used, "\n")) return -1;
    return (int)used;
}

/* ---------- 内置启发式：字节分类 ---------- */
typedef enum {
    FG_RUN_ZERO = 0,    /* 连续 0x00 */
    FG_RUN_PRINT,       /* 连续可打印 ASCII */
    FG_INT16,           /* 2 字节整数 */
    FG_INT32,           /* 4 字节整数 */
    FG_BYTE             /* 单字节 */
} field_kind_t;

static bool is_print(unsigned char c)
{
    return c >= 0x20 && c < 0x7f;
}

/* 端序保守推断：看前 16 字节中 4 字节对齐位置的小值整数分布。
 * 无法判断时返回 UNKNOWN（不臆造）。 */
static np_bg_endian_t guess_endian(const uint8_t *data, size_t size)
{
    size_t i, le = 0, be = 0;
    size_t lim = size < 64 ? size : 64;
    for (i = 0; i + 4 <= lim; i += 4) {
        uint32_t vle = (uint32_t)data[i] | ((uint32_t)data[i + 1] << 8) |
                       ((uint32_t)data[i + 2] << 16) | ((uint32_t)data[i + 3] << 24);
        uint32_t vbe = ((uint32_t)data[i] << 24) | ((uint32_t)data[i + 1] << 16) |
                       ((uint32_t)data[i + 2] << 8) | (uint32_t)data[i + 3];
        /* 小端常见：低字节为 ASCII 或 1/2/4 等小整数，高字节为 0 */
        if (data[i + 3] == 0 && data[i + 2] == 0 && vle > 0 && vle < 0x10000) le++;
        if (data[i] == 0 && data[i + 1] == 0 && vbe > 0 && vbe < 0x10000) be++;
    }
    if (le > be && le >= 2) return NP_BG_LITTLE;
    if (be > le && be >= 2) return NP_BG_BIG;
    return NP_BG_UNKNOWN;
}

/*  classify 一段连续可打印串的长度 */
static size_t run_print_len(const uint8_t *data, size_t pos, size_t size)
{
    size_t n = 0;
    while (pos + n < size && is_print(data[pos + n])) n++;
    return n;
}

static size_t run_zero_len(const uint8_t *data, size_t pos, size_t size)
{
    size_t n = 0;
    while (pos + n < size && data[pos + n] == 0) n++;
    return n;
}

np_bg_status_t np_bg_generate_builtin(const uint8_t *data, size_t size,
                                      const char *source, int max_fields,
                                      np_bg_result_t *out)
{
    size_t used = 0, pos = 0;
    int nfields = 0;
    np_bg_endian_t endian;

    if (!data || !out || size == 0) return NP_BG_ERR_ARG;
    if (max_fields <= 0) return NP_BG_ERR_ARG;
    if (max_fields > NP_BG_MAX_FIELDS) max_fields = NP_BG_MAX_FIELDS;
    memset(out, 0, sizeof(*out));

    endian = guess_endian(data, size);
    out->source = NP_BG_BUILTIN;
    out->endian = endian;
    scpy(out->source_name, sizeof(out->source_name),
         source && source[0] ? source : "(样例字节)");
    out->candidate = true;
    out->readonly = true;

    /* provenance 头 */
    if (!appendf(out->template, sizeof(out->template), &used,
        "// 候选·待确认 · H6 二进制模板（内置启发式，非格式权威解释）\n"
        "// 来源：%s · 样例 %llu 字节 · 端序推断：%s\n"
        "// 说明：仅对样例字节做保守字段切分；未验证结构/循环/校验和，"
        "字段语义需人工确认。\n\n",
        out->source_name, (unsigned long long)size,
        np_bg_endian_name(endian))) return NP_BG_ERR_FULL;
    if (endian == NP_BG_LITTLE &&
        !appendf(out->template, sizeof(out->template), &used,
                 "LittleEndian();\n")) return NP_BG_ERR_FULL;
    else if (endian == NP_BG_BIG &&
             !appendf(out->template, sizeof(out->template), &used,
                      "BigEndian();\n")) return NP_BG_ERR_FULL;

    while (pos < size && nfields < max_fields) {
        size_t zrun, prun;
        char name[32];

        zrun = run_zero_len(data, pos, size);
        if (zrun >= 2) {
            snprintf(name, sizeof(name), "pad_%02llx", (unsigned long long)pos);
            if (!appendf(out->template, sizeof(out->template), &used,
                         "ubyte %s[%llu]; // 零填充\n", name,
                         (unsigned long long)zrun)) return NP_BG_ERR_FULL;
            pos += zrun; nfields++; continue;
        }

        prun = run_print_len(data, pos, size);
        if (prun >= 3) {
            snprintf(name, sizeof(name), "str_%02llx", (unsigned long long)pos);
            if (!appendf(out->template, sizeof(out->template), &used,
                         "char %s[%llu]; // 可打印串\n", name,
                         (unsigned long long)prun)) return NP_BG_ERR_FULL;
            pos += prun; nfields++; continue;
        }

        if (pos + 4 <= size) {
            snprintf(name, sizeof(name), "u32_%02llx", (unsigned long long)pos);
            if (!appendf(out->template, sizeof(out->template), &used,
                         "uint32 %s;\n", name)) return NP_BG_ERR_FULL;
            pos += 4; nfields++; continue;
        }
        if (pos + 2 <= size) {
            snprintf(name, sizeof(name), "u16_%02llx", (unsigned long long)pos);
            if (!appendf(out->template, sizeof(out->template), &used,
                         "uint16 %s;\n", name)) return NP_BG_ERR_FULL;
            pos += 2; nfields++; continue;
        }

        snprintf(name, sizeof(name), "b_%02llx", (unsigned long long)pos);
        if (!appendf(out->template, sizeof(out->template), &used,
                     "ubyte %s;\n", name)) return NP_BG_ERR_FULL;
        pos++; nfields++;
    }

    out->ninferred = nfields;
    out->conf = 45;  /* 保守：仅靠样例字节，语义未确认 */
    if (nfields < (int)((size + 3) / 4))
        scpy(out->note, sizeof(out->note),
             "字段数受 max_fields 限制，未覆盖全部样例字节。");
    else
        scpy(out->note, sizeof(out->note),
             "样例字节的保守线性切分；循环/结构/校验和未建模，需人工确认。");

    return NP_BG_OK;
}

/* ---------- 外部 AI 后端 ---------- */
np_bg_status_t np_bg_generate_external(const uint8_t *data, size_t size,
                                       const char *prompt, const char *source,
                                       np_bg_generate_fn fn, void *user,
                                       np_bg_result_t *out)
{
    char raw[NP_BG_MAX_TEMPLATE];
    char clean[NP_BG_MAX_TEMPLATE];
    char err[256];
    size_t used = 0;

    if (!data || !fn || !out || size == 0) return NP_BG_ERR_ARG;
    memset(out, 0, sizeof(*out));
    memset(raw, 0, sizeof(raw));

    if (!np_bg_build_context(data, size, prompt, source, raw, sizeof raw))
        return NP_BG_ERR_FULL;
    /* raw 是上下文包；后端把模板 DSL 写入 clean */
    if (!fn(raw, clean, sizeof clean, user)) return NP_BG_ERR_BACKEND;
    np_bg_sanitize(clean, clean, sizeof clean);
    if (!clean[0]) return NP_BG_ERR_BACKEND;

    /* 语法门禁：必须通过 np_bt_validate */
    if (!np_bt_validate(clean, err, sizeof err)) return NP_BG_ERR_SYNTAX;

    memset(out, 0, sizeof(*out));
    out->source = NP_BG_EXTERNAL;
    out->endian = NP_BG_UNKNOWN;  /* AI 模板端序由脚本自身声明，不臆测 */
    scpy(out->source_name, sizeof(out->source_name),
         source && source[0] ? source : "(AI 后端)");
    if (!appendf(out->template, sizeof(out->template), &used,
        "// 候选·待确认 · H6 二进制模板（注入 AI 后端，未经人工确认）\n"
        "// 来源：%s · 样例 %llu 字节 · 描述：%s\n"
        "// 说明：后端输出视为不可信；已通过 np_bt 语法校验，"
        "但语义正确性由后端与人工审查负责。默认只读。\n\n",
        out->source_name, (unsigned long long)size,
        prompt && prompt[0] ? prompt : "(无描述)")) return NP_BG_ERR_FULL;
    if (!appendf(out->template, sizeof(out->template), &used,
                 "%s", clean)) return NP_BG_ERR_FULL;

    out->candidate = true;
    out->readonly = true;
    out->conf = 50;
    scpy(out->note, sizeof(out->note),
         "AI 后端生成并经过语法校验；语义需人工确认，未验证字段一致性。");
    return NP_BG_OK;
}

/* ---------- 结构树解析（薄封装） ---------- */
bool np_bg_parse_tree(const char *template_text,
                      const uint8_t *data, size_t size,
                      np_bt_result *out)
{
    if (!template_text || !data || !out) return false;
    return np_bt_execute(template_text, data, size, out);
}

/* ---------- 渲染 ---------- */
int np_bg_render(const np_bg_result_t *r, char *out, size_t cap)
{
    size_t used = 0;
    if (!r || !out || cap == 0) return -1;
    out[0] = '\0';
    if (!appendf(out, cap, &used,
        "# H6 二进制模板生成报告\n\n"
        "- 来源：%s\n"
        "- 生成方式：%s\n"
        "- 端序推断：%s\n"
        "- 置信度：%d/100（保守）\n"
        "- 推断字段数：%d\n"
        "- 状态：候选·待确认 · 默认只读\n\n"
        "## 诚实说明\n%s\n\n"
        "## 模板 DSL\n```\n%s\n```\n",
        r->source_name, np_bg_source_name(r->source),
        np_bg_endian_name(r->endian), r->conf, r->ninferred,
        r->note[0] ? r->note : "—", r->template))
        return -1;
    return (int)used;
}
