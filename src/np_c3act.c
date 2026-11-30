/* np_c3act.c — C3: 智能动作包（导入/导出）实现.
 *
 * 纯 C99、UI-free；自带最小 JSON 解析器（字符串/数组/对象足够，见下）；
 * 只读内存操作，不写文件、不联网、不 spawn。所有失败路径 fail-closed。
 */
#include "np_c3act.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ============================================================ 枚举名 == */

/* 顺序与 np_c3act.h 的枚举值一一对应（BOTH/SELECTION 为零默认值）。 */
static const char *const k_tracks[] = { "both", "text", "binary" };
static const char *const k_ctxs[] = { "selection", "none", "file", "full" };
static const char *const k_outs[] = { "answer", "diff", "insert", "copy" };

const char *np_c3_track_name(int t)
{
    return (t >= 0 && t < (int)(sizeof k_tracks / sizeof k_tracks[0]))
         ? k_tracks[t] : "?";
}

const char *np_c3_ctx_name(int c)
{
    return (c >= 0 && c < (int)(sizeof k_ctxs / sizeof k_ctxs[0]))
         ? k_ctxs[c] : "?";
}

const char *np_c3_out_name(int o)
{
    return (o >= 0 && o < (int)(sizeof k_outs / sizeof k_outs[0]))
         ? k_outs[o] : "?";
}

static int enum_parse(const char *s, const char *const *tbl, int n)
{
    int i;
    if (!s) return -1;
    for (i = 0; i < n; ++i)
        if (strcmp(s, tbl[i]) == 0) return i;
    return -1;
}

int np_c3_track_parse(const char *s)
{
    return enum_parse(s, k_tracks, (int)(sizeof k_tracks / sizeof k_tracks[0]));
}

int np_c3_ctx_parse(const char *s)
{
    return enum_parse(s, k_ctxs, (int)(sizeof k_ctxs / sizeof k_ctxs[0]));
}

int np_c3_out_parse(const char *s)
{
    return enum_parse(s, k_outs, (int)(sizeof k_outs / sizeof k_outs[0]));
}

/* ============================================================ 小工具 == */

static void append_str(char *out, size_t cap, size_t *pos, const char *s)
{
    size_t n;
    if (!out || *pos >= cap) return;
    n = strlen(s);
    if (*pos + n >= cap) n = cap - 1 - *pos;    /* 截断（调用方负责判满） */
    memcpy(out + *pos, s, n);
    *pos += n;
    out[*pos] = '\0';
}

static void append_ch(char *out, size_t cap, size_t *pos, char c)
{
    char tmp[2] = { c, '\0' };
    append_str(out, cap, pos, tmp);
}

static bool is_hex_digit(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
           (c >= 'A' && c <= 'F');
}

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* JSON 字符串转义：仅 " \ 与 <0x20 控制字符；UTF-8 高位字节原样保留。 */
static void json_escape(char *out, size_t cap, size_t *pos,
                        const char *s, size_t len)
{
    size_t i;
    for (i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
        case '"':  append_str(out, cap, pos, "\\\""); break;
        case '\\': append_str(out, cap, pos, "\\\\"); break;
        case '\b': append_str(out, cap, pos, "\\b");  break;
        case '\f': append_str(out, cap, pos, "\\f");  break;
        case '\n': append_str(out, cap, pos, "\\n");  break;
        case '\r': append_str(out, cap, pos, "\\r");  break;
        case '\t': append_str(out, cap, pos, "\\t");  break;
        default:
            if (c < 0x20) {
                char buf[8];
                snprintf(buf, sizeof buf, "\\u%04x", (unsigned)c);
                append_str(out, cap, pos, buf);
            } else {
                append_ch(out, cap, pos, (char)c);
            }
        }
    }
}

/* ========================================================= 导出 == */

np_c3_status_t np_c3_export(const np_c3_action_t *acts, int n,
                            const char *pkg_name, const char *pkg_version,
                            const char *author,
                            char *out, size_t cap)
{
    size_t pos = 0;
    int i;
    if (!out || cap == 0) return NP_C3_ERR_ARG;
    if (n < 0 || (n > 0 && !acts)) return NP_C3_ERR_ARG;
    if (n > NP_C3_MAX_ACTIONS) return NP_C3_ERR_FULL;
    out[0] = '\0';

    append_str(out, cap, &pos, "{\n");
    append_str(out, cap, &pos, "  \"package\": \"");
    json_escape(out, cap, &pos, pkg_name ? pkg_name : "",
                pkg_name ? strlen(pkg_name) : 0);
    append_str(out, cap, &pos, "\",\n");
    append_str(out, cap, &pos, "  \"version\": \"");
    json_escape(out, cap, &pos, pkg_version ? pkg_version : "",
                pkg_version ? strlen(pkg_version) : 0);
    append_str(out, cap, &pos, "\",\n");
    append_str(out, cap, &pos, "  \"author\": \"");
    json_escape(out, cap, &pos, author ? author : "",
                author ? strlen(author) : 0);
    append_str(out, cap, &pos, "\",\n");
    append_str(out, cap, &pos, "  \"actions\": [\n");

    for (i = 0; i < n; ++i) {
        const np_c3_action_t *a = &acts[i];
        append_str(out, cap, &pos, "    {\n");
        append_str(out, cap, &pos, "      \"name\": \"");
        json_escape(out, cap, &pos, a->name, strlen(a->name));
        append_str(out, cap, &pos, "\",\n");
        append_str(out, cap, &pos, "      \"instruction\": \"");
        json_escape(out, cap, &pos, a->inst, strlen(a->inst));
        append_str(out, cap, &pos, "\",\n");
        append_str(out, cap, &pos, "      \"track\": \"");
        append_str(out, cap, &pos, np_c3_track_name(a->track));
        append_str(out, cap, &pos, "\",\n");
        if (a->filetypes[0]) {
            const char *p = a->filetypes;
            append_str(out, cap, &pos, "      \"filetypes\": [");
            for (;;) {
                const char *comma = strchr(p, ',');
                size_t seg = comma ? (size_t)(comma - p) : strlen(p);
                append_str(out, cap, &pos, "\"");
                json_escape(out, cap, &pos, p, seg);
                append_str(out, cap, &pos, "\"");
                if (!comma) break;
                append_str(out, cap, &pos, ", ");
                p = comma + 1;
            }
            append_str(out, cap, &pos, "],\n");
        }
        if (a->magic[0]) {
            append_str(out, cap, &pos, "      \"magic\": \"");
            json_escape(out, cap, &pos, a->magic, strlen(a->magic));
            append_str(out, cap, &pos, "\",\n");
        }
        append_str(out, cap, &pos, "      \"context\": \"");
        append_str(out, cap, &pos, np_c3_ctx_name(a->ctx));
        append_str(out, cap, &pos, "\",\n");
        append_str(out, cap, &pos, "      \"output\": \"");
        append_str(out, cap, &pos, np_c3_out_name(a->out));
        append_str(out, cap, &pos, "\"\n");
        append_str(out, cap, &pos, i + 1 < n ? "    },\n" : "    }\n");
        /* 容量检查：append_* 截断时不报错，这里判满兜底 */
        if (pos >= cap - 1) { out[0] = '\0'; return NP_C3_ERR_FULL; }
    }

    append_str(out, cap, &pos, "  ]\n}\n");
    if (pos >= cap) { out[0] = '\0'; return NP_C3_ERR_FULL; }
    return NP_C3_OK;
}

/* ===================================================== JSON 解析器 == */

typedef struct jparser {
    const char *p;          /* 当前位置 */
    const char *start;      /* 起始（算行号用） */
    int line;
    np_c3_status_t err;     /* NP_C3_OK 或首个错误 */
    int depth;
} jparser;

#define JP_MAX_DEPTH 16

static void jp_fail(jparser *jp, np_c3_status_t st)
{
    if (jp->err == NP_C3_OK) jp->err = st;
}

static void jp_ws(jparser *jp)
{
    for (;;) {
        char c = *jp->p;
        if (c == '\n') { jp->line++; jp->p++; }
        else if (c == ' ' || c == '\t' || c == '\r') jp->p++;
        else break;
    }
}

static bool jp_expect(jparser *jp, char c)
{
    jp_ws(jp);
    if (*jp->p != c) { jp_fail(jp, NP_C3_ERR_PARSE); return false; }
    jp->p++;
    return true;
}

/* \uXXXX → UTF-8（含代理对组合；坏转义 fail-closed）。 */
static int utf8_encode(unsigned int cp, char *out)
{
    if (cp < 0x80) { out[0] = (char)cp; return 1; }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

static bool jp_hex4(jparser *jp, unsigned int *out)
{
    unsigned int v = 0;
    int i;
    for (i = 0; i < 4; ++i) {
        int h = hex_val(jp->p[i]);
        if (h < 0) return false;
        v = (v << 4) | (unsigned)h;
    }
    jp->p += 4;
    *out = v;
    return true;
}

/* 解析带转义的 JSON 字符串字面量到 out（含 NUL 终止）。
 * 超长 → ERR_BAD（fail-closed，不截断）。 */
static bool jp_string(jparser *jp, char *out, size_t cap)
{
    size_t pos = 0;
    if (!jp_expect(jp, '"')) return false;
    for (;;) {
        char c = *jp->p;
        if (c == '\0' || c == '\n') { jp_fail(jp, NP_C3_ERR_PARSE); return false; }
        if (c == '"') { jp->p++; out[pos] = '\0'; return true; }
        if (c == '\\') {
            char e;
            char buf[4];
            int n = 0;
            jp->p++;
            e = *jp->p;
            switch (e) {
            case '"':  buf[0] = '"';  n = 1; break;
            case '\\': buf[0] = '\\'; n = 1; break;
            case '/':  buf[0] = '/';  n = 1; break;
            case 'b':  buf[0] = '\b'; n = 1; break;
            case 'f':  buf[0] = '\f'; n = 1; break;
            case 'n':  buf[0] = '\n'; n = 1; break;
            case 'r':  buf[0] = '\r'; n = 1; break;
            case 't':  buf[0] = '\t'; n = 1; break;
            case 'u': {
                unsigned int cp;
                jp->p++;
                if (!jp_hex4(jp, &cp)) { jp_fail(jp, NP_C3_ERR_PARSE); return false; }
                if (cp >= 0xD800 && cp <= 0xDBFF && jp->p[0] == '\\' &&
                    jp->p[1] == 'u') {
                    unsigned int lo;
                    const char *save = jp->p;
                    jp->p += 2;
                    if (!jp_hex4(jp, &lo) || lo < 0xDC00 || lo > 0xDFFF) {
                        /* 孤立高代理：回退，按原样编码（U+FFFD 语义太激进，
                         * 直接拒绝更符合 fail-closed） */
                        jp->p = save;
                        jp_fail(jp, NP_C3_ERR_BAD);
                        return false;
                    }
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                } else if (cp >= 0xD800 && cp <= 0xDFFF) {
                    jp_fail(jp, NP_C3_ERR_BAD);
                    return false;
                }
                n = utf8_encode(cp, buf);
                break;
            }
            default:
                jp_fail(jp, NP_C3_ERR_PARSE);
                return false;
            }
            /* 单字符转义只消费了转义符本身，需再进一位；
             * \u 分支已消费到 4 位 hex 末尾，不能再进。 */
            if (e != 'u') jp->p++;
            if (pos + (size_t)n >= cap) { jp_fail(jp, NP_C3_ERR_BAD); return false; }
            memcpy(out + pos, buf, (size_t)n);
            pos += (size_t)n;
            continue;
        }
        if (pos + 1 >= cap) { jp_fail(jp, NP_C3_ERR_BAD); return false; }
        out[pos++] = c;
        jp->p++;
    }
}

/* 跳过字符串字面量（不落缓冲，未知键容错不受容量限制）。 */
static bool jp_skip_string(jparser *jp)
{
    if (!jp_expect(jp, '"')) return false;
    for (;;) {
        char c = *jp->p;
        if (c == '\0' || c == '\n') { jp_fail(jp, NP_C3_ERR_PARSE); return false; }
        if (c == '"') { jp->p++; return true; }
        if (c == '\\') {
            if (jp->p[1] == '\0') { jp_fail(jp, NP_C3_ERR_PARSE); return false; }
            jp->p += 2;
            continue;
        }
        jp->p++;
    }
}

/* 跳过任意 JSON 值（未知键容错）。数组/对象递归，深度限 JP_MAX_DEPTH。 */
static bool jp_skip_value(jparser *jp);

/* 跳过对象/数组（对象成员需跳过键名）。递归深度限 JP_MAX_DEPTH。 */
static bool jp_skip_composite(jparser *jp, char open, char close)
{
    jp->depth++;
    if (jp->depth > JP_MAX_DEPTH) { jp_fail(jp, NP_C3_ERR_BAD); return false; }
    if (!jp_expect(jp, open)) return false;
    jp_ws(jp);
    if (*jp->p == close) { jp->p++; jp->depth--; return true; }
    for (;;) {
        if (open == '{') {
            if (!jp_skip_string(jp)) return false;      /* 键名 */
            if (!jp_expect(jp, ':')) return false;
        }
        if (!jp_skip_value(jp)) return false;
        jp_ws(jp);
        if (*jp->p == ',') { jp->p++; continue; }
        if (*jp->p == close) { jp->p++; jp->depth--; return true; }
        jp_fail(jp, NP_C3_ERR_PARSE);
        return false;
    }
}

static bool jp_skip_value(jparser *jp)
{
    jp_ws(jp);
    switch (*jp->p) {
    case '"': return jp_skip_string(jp);
    case '{': return jp_skip_composite(jp, '{', '}');
    case '[': return jp_skip_composite(jp, '[', ']');
    default: {
        /* number / true / false / null：扫到分隔符为止 */
        const char *s = jp->p;
        while (*jp->p && *jp->p != ',' && *jp->p != '}' && *jp->p != ']' &&
               *jp->p != '\n' && *jp->p != ' ' && *jp->p != '\t' && *jp->p != '\r')
            jp->p++;
        if (jp->p == s) { jp_fail(jp, NP_C3_ERR_PARSE); return false; }
        return true;
    }
    }
}

/* 前向声明（互相递归）。 */
static bool jp_parse_action(jparser *jp, np_c3_action_t *a);
static bool jp_parse_filetypes(jparser *jp, np_c3_action_t *a);

/* filetypes：字符串数组（逐项 "*.ext"）或单个逗号分隔字符串。 */
static bool jp_parse_filetypes(jparser *jp, np_c3_action_t *a)
{
    char item[NP_C3_FILETYPES_CAP];
    a->filetypes[0] = '\0';
    jp_ws(jp);
    if (*jp->p == '"') {                        /* 单字符串形式 */
        if (!jp_string(jp, a->filetypes, sizeof a->filetypes)) return false;
        if (strstr(a->filetypes, "|")) { jp_fail(jp, NP_C3_ERR_BAD); return false; }
        return true;
    }
    if (!jp_expect(jp, '[')) return false;
    jp_ws(jp);
    if (*jp->p == ']') { jp->p++; return true; }
    for (;;) {
        size_t cur = strlen(a->filetypes);
        if (!jp_string(jp, item, sizeof item)) return false;
        if (item[0] != '*' || item[1] != '.' || item[2] == '\0' ||
            strchr(item, '|') || strchr(item, ',')) {
            jp_fail(jp, NP_C3_ERR_BAD);
            return false;
        }
        if (cur > 0) {
            if (cur + 1 >= sizeof a->filetypes) {
                jp_fail(jp, NP_C3_ERR_BAD);
                return false;
            }
            a->filetypes[cur] = ',';
            a->filetypes[cur + 1] = '\0';
            cur++;
        }
        if (cur + strlen(item) >= sizeof a->filetypes) {
            jp_fail(jp, NP_C3_ERR_BAD);
            return false;
        }
        memcpy(a->filetypes + cur, item, strlen(item) + 1);
        jp_ws(jp);
        if (*jp->p == ',') { jp->p++; continue; }
        if (*jp->p == ']') { jp->p++; return true; }
        jp_fail(jp, NP_C3_ERR_PARSE);
        return false;
    }
}

static bool jp_parse_action(jparser *jp, np_c3_action_t *a)
{
    char key[128];
    char val[NP_C3_INST_CAP];
    bool have_name = false, have_inst = false;

    memset(a, 0, sizeof *a);
    a->track = NP_C3_TRACK_BOTH;
    a->ctx = NP_C3_CTX_SELECTION;
    a->out = NP_C3_OUT_ANSWER;

    if (!jp_expect(jp, '{')) return false;
    jp_ws(jp);
    if (*jp->p == '}') { jp->p++; jp_fail(jp, NP_C3_ERR_BAD); return false; }
    for (;;) {
        if (!jp_string(jp, key, sizeof key)) return false;
        jp_ws(jp);
        if (*jp->p != ':') { jp_fail(jp, NP_C3_ERR_PARSE); return false; }
        jp->p++;
        jp_ws(jp);

        /* 已知键：name / instruction 就地解析（统一超长判定） */
        if (strcmp(key, "name") == 0 || strcmp(key, "instruction") == 0) {
            bool is_name = strcmp(key, "name") == 0;
            char *dst = is_name ? a->name : a->inst;
            size_t cap = is_name ? sizeof a->name : sizeof a->inst;
            size_t len;
            if (!jp_string(jp, val, sizeof val)) return false;
            len = strlen(val);
            if (len >= cap) { jp_fail(jp, NP_C3_ERR_BAD); return false; }
            memcpy(dst, val, len + 1);
            if (is_name) have_name = true; else have_inst = true;
        } else if (strcmp(key, "track") == 0) {
            if (!jp_string(jp, val, sizeof val)) return false;
            a->track = np_c3_track_parse(val);
            if (a->track < 0) { jp_fail(jp, NP_C3_ERR_BAD); return false; }
        } else if (strcmp(key, "context") == 0) {
            if (!jp_string(jp, val, sizeof val)) return false;
            a->ctx = np_c3_ctx_parse(val);
            if (a->ctx < 0) { jp_fail(jp, NP_C3_ERR_BAD); return false; }
        } else if (strcmp(key, "output") == 0) {
            if (!jp_string(jp, val, sizeof val)) return false;
            a->out = np_c3_out_parse(val);
            if (a->out < 0) { jp_fail(jp, NP_C3_ERR_BAD); return false; }
        } else if (strcmp(key, "magic") == 0) {
            size_t i;
            if (!jp_string(jp, a->magic, sizeof a->magic)) return false;
            for (i = 0; a->magic[i]; ++i)
                if (!is_hex_digit(a->magic[i]) && a->magic[i] != ' ' &&
                    a->magic[i] != '\t') {
                    jp_fail(jp, NP_C3_ERR_BAD);
                    return false;
                }
        } else if (strcmp(key, "filetypes") == 0) {
            if (!jp_parse_filetypes(jp, a)) return false;
        } else {
            if (!jp_skip_value(jp)) return false;
        }
        jp_ws(jp);
        if (*jp->p == ',') { jp->p++; jp_ws(jp); continue; }
        if (*jp->p == '}') { jp->p++; break; }
        jp_fail(jp, NP_C3_ERR_PARSE);
        return false;
    }
    if (!have_name || !have_inst || a->name[0] == '\0' || a->inst[0] == '\0') {
        jp_fail(jp, NP_C3_ERR_BAD);
        return false;
    }
    return true;
}

np_c3_status_t np_c3_parse(const char *text, np_c3_package_t *pkg,
                           int *err_line)
{
    jparser jp;
    char key[128];

    if (err_line) *err_line = 0;
    if (!text || !pkg) return NP_C3_ERR_ARG;
    memset(pkg, 0, sizeof *pkg);

    jp.p = jp.start = text;
    jp.line = 1;
    jp.err = NP_C3_OK;
    jp.depth = 0;

    jp_ws(&jp);
    if (*jp.p != '{') {
        if (err_line) *err_line = jp.line;
        return NP_C3_ERR_PARSE;
    }
    jp.p++;
    jp_ws(&jp);
    if (*jp.p == '}') {
        if (err_line) *err_line = jp.line;
        return NP_C3_ERR_BAD;                   /* 空对象连 package 都没有 */
    }
    for (;;) {
        if (!jp_string(&jp, key, sizeof key)) goto fail;
        jp_ws(&jp);
        if (*jp.p != ':') { jp_fail(&jp, NP_C3_ERR_PARSE); goto fail; }
        jp.p++;
        jp_ws(&jp);
        if (strcmp(key, "package") == 0) {
            if (!jp_string(&jp, pkg->pkg_name, sizeof pkg->pkg_name)) goto fail;
        } else if (strcmp(key, "version") == 0) {
            if (!jp_string(&jp, pkg->version, sizeof pkg->version)) goto fail;
        } else if (strcmp(key, "author") == 0) {
            if (!jp_string(&jp, pkg->author, sizeof pkg->author)) goto fail;
        } else if (strcmp(key, "actions") == 0) {
            if (!jp_expect(&jp, '[')) goto fail;
            jp_ws(&jp);
            if (*jp.p == ']') { jp.p++; }
            else {
                for (;;) {
                    if (pkg->n >= NP_C3_MAX_ACTIONS) {
                        jp_fail(&jp, NP_C3_ERR_FULL);
                        goto fail;
                    }
                    if (!jp_parse_action(&jp, &pkg->actions[pkg->n])) goto fail;
                    pkg->n++;
                    jp_ws(&jp);
                    if (*jp.p == ',') { jp.p++; jp_ws(&jp); continue; }
                    if (*jp.p == ']') { jp.p++; break; }
                    jp_fail(&jp, NP_C3_ERR_PARSE);
                    goto fail;
                }
            }
        } else {
            if (!jp_skip_value(&jp)) goto fail;
        }
        jp_ws(&jp);
        if (*jp.p == ',') { jp.p++; jp_ws(&jp); continue; }
        if (*jp.p == '}') { jp.p++; break; }
        jp_fail(&jp, NP_C3_ERR_PARSE);
        goto fail;
    }
    /* 尾部只允许空白 */
    jp_ws(&jp);
    if (*jp.p != '\0') {
        jp_fail(&jp, NP_C3_ERR_PARSE);
        goto fail;
    }
    if (jp.err != NP_C3_OK) {
fail:
        if (err_line) *err_line = jp.line;
        return jp.err != NP_C3_OK ? jp.err : NP_C3_ERR_PARSE;
    }
    /* 必填：package 非空、至少一条动作 */
    if (pkg->pkg_name[0] == '\0' || pkg->n == 0) {
        if (err_line) *err_line = jp.line;
        return NP_C3_ERR_BAD;
    }
    return NP_C3_OK;
}

/* ======================================================= 校验/合并 == */

np_c3_status_t np_c3_validate(const np_c3_package_t *pkg,
                              char *msg, size_t msgcap)
{
    int i;
    if (msg && msgcap > 0) msg[0] = '\0';
    if (!pkg) return NP_C3_ERR_ARG;
    if (pkg->pkg_name[0] == '\0') {
        if (msg && msgcap > 0)
            snprintf(msg, msgcap, "包名缺失");
        return NP_C3_ERR_BAD;
    }
    if (pkg->n <= 0 || pkg->n > NP_C3_MAX_ACTIONS) {
        if (msg && msgcap > 0)
            snprintf(msg, msgcap, "动作数 %d 越界（1..%d）",
                     pkg->n, NP_C3_MAX_ACTIONS);
        return NP_C3_ERR_BAD;
    }
    for (i = 0; i < pkg->n; ++i) {
        const np_c3_action_t *a = &pkg->actions[i];
        if (a->name[0] == '\0' || a->inst[0] == '\0') {
            if (msg && msgcap > 0)
                snprintf(msg, msgcap, "动作 #%d 名称或指令为空", i + 1);
            return NP_C3_ERR_BAD;
        }
        if (a->track < 0 || a->ctx < 0 || a->out < 0) {
            if (msg && msgcap > 0)
                snprintf(msg, msgcap, "动作 #%d 枚举越界", i + 1);
            return NP_C3_ERR_BAD;
        }
        if (strlen(a->filetypes) >= sizeof a->filetypes ||
            strlen(a->magic) >= sizeof a->magic) {
            if (msg && msgcap > 0)
                snprintf(msg, msgcap, "动作 #%d 元数据超长", i + 1);
            return NP_C3_ERR_BAD;
        }
    }
    return NP_C3_OK;
}

np_c3_status_t np_c3_merge(const np_c3_package_t *pkg,
                           np_c3_action_t *acts, int *count, int max,
                           char *log, size_t logcap)
{
    int i, j;
    int replaced = 0, added = 0;
    size_t lpos = 0;
    np_c3_status_t st = np_c3_validate(pkg, NULL, 0);
    if (st != NP_C3_OK) return st;
    if (!acts || !count || max <= 0 || *count < 0 || *count > max)
        return NP_C3_ERR_ARG;
    if (log && logcap > 0) log[0] = '\0';

    /* 两阶段：先判定容量，后落盘——fail-closed 不做部分合并。 */
    {
        int adds = 0;
        for (i = 0; i < pkg->n; ++i) {
            bool hit = false;
            for (j = 0; j < *count; ++j)
                if (strcmp(acts[j].name, pkg->actions[i].name) == 0) {
                    hit = true;
                    break;
                }
            if (!hit) adds++;
        }
        if (*count - (pkg->n - adds) + adds > max) return NP_C3_ERR_FULL;
    }

    for (i = 0; i < pkg->n; ++i) {
        const np_c3_action_t *src = &pkg->actions[i];
        bool hit = false;
        for (j = 0; j < *count; ++j) {
            if (strcmp(acts[j].name, src->name) == 0) {
                acts[j] = *src;
                hit = true;
                replaced++;
                if (log && logcap > 0) {
                    char row[NP_C3_NAME_CAP + 32];
                    snprintf(row, sizeof row, "替换: %s\n", src->name);
                    append_str(log, logcap, &lpos, row);
                }
                break;
            }
        }
        if (!hit) {
            acts[*count] = *src;
            (*count)++;
            added++;
            if (log && logcap > 0) {
                char row[NP_C3_NAME_CAP + 32];
                snprintf(row, sizeof row, "新增: %s\n", src->name);
                append_str(log, logcap, &lpos, row);
            }
        }
    }
    if (log && logcap > 0) {
        char row[96];
        snprintf(row, sizeof row, "汇总: 新增 %d · 替换 %d · 共 %d\n",
                 added, replaced, *count);
        append_str(log, logcap, &lpos, row);
    }
    return NP_C3_OK;
}

/* ==================================================== 适用性判定 == */

/* 提取扩展名（小写化到 buf）。 */
static bool ext_of(const char *filename, char *buf, size_t cap)
{
    const char *dot, *slash;
    size_t n, i;
    if (!filename || !buf || cap == 0) return false;
    slash = strrchr(filename, '/');
#ifdef _WIN32
    {
        const char *bs = strrchr(filename, '\\');
        if (bs && (!slash || bs > slash)) slash = bs;
    }
#endif
    dot = strrchr(slash ? slash : filename, '.');
    if (!dot || dot[1] == '\0') return false;
    n = strlen(dot + 1);
    if (n >= cap) return false;
    for (i = 0; i < n; ++i) {
        char c = dot[1 + i];
        buf[i] = (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
    }
    buf[n] = '\0';
    return true;
}

/* magic hex 串 → 字节序列。返回字节数；格式非法返回 -1。 */
static int magic_bytes(const char *magic, unsigned char *bytes, size_t cap)
{
    int hi = -1, n = 0;
    const char *p;
    for (p = magic; *p; ++p) {
        if (*p == ' ' || *p == '\t') continue;
        {
            int v = hex_val(*p);
            if (v < 0) return -1;
            if (hi < 0) { hi = v; }
            else {
                if ((size_t)n >= cap) return -1;
                bytes[n++] = (unsigned char)((hi << 4) | v);
                hi = -1;
            }
        }
    }
    return hi >= 0 ? -1 : n;                    /* 半字节悬挂 → 非法 */
}

bool np_c3_matches_file(const np_c3_action_t *act,
                        const char *filename,
                        const unsigned char *head, size_t head_len)
{
    char ext[32];
    bool ft_ok = true, mg_ok = true;
    if (!act) return false;
    if (act->filetypes[0]) {
        ft_ok = false;
        if (ext_of(filename, ext, sizeof ext)) {
            const char *p = act->filetypes;
            for (;;) {
                const char *comma = strchr(p, ',');
                size_t seg = comma ? (size_t)(comma - p) : strlen(p);
                /* 条目形如 "*.md"；比较 "." 后的部分 */
                if (seg > 2 && p[0] == '*' && p[1] == '.') {
                    size_t k;
                    bool hit = seg - 2 == strlen(ext);
                    for (k = 0; hit && k < seg - 2; ++k) {
                        char c = p[2 + k];
                        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
                        if (c != ext[k]) hit = false;
                    }
                    if (hit) { ft_ok = true; break; }
                }
                if (!comma) break;
                p = comma + 1;
            }
        }
    }
    if (act->magic[0]) {
        unsigned char want[32];
        int n = magic_bytes(act->magic, want, sizeof want);
        if (n <= 0 || head_len < (size_t)n ||
            (head && memcmp(head, want, (size_t)n) != 0))
            mg_ok = false;
        if (!head) mg_ok = false;               /* 有魔数约束但无内容 → 不适配 */
    }
    return ft_ok && mg_ok;
}

/* ============================================================ 报告 == */

np_c3_status_t np_c3_render(const np_c3_package_t *pkg, char *out, size_t cap)
{
    size_t pos = 0;
    char row[512];
    int i;
    if (!out || cap == 0) return NP_C3_ERR_ARG;
    {
        np_c3_status_t st = np_c3_validate(pkg, NULL, 0);
        if (st != NP_C3_OK) return st;
    }
    out[0] = '\0';
    append_str(out, cap, &pos, "# 动作规则包：");
    append_str(out, cap, &pos, pkg->pkg_name);
    if (pkg->version[0]) {
        append_str(out, cap, &pos, " v");
        append_str(out, cap, &pos, pkg->version);
    }
    if (pkg->author[0]) {
        append_str(out, cap, &pos, "（作者：");
        append_str(out, cap, &pos, pkg->author);
        append_str(out, cap, &pos, "）");
    }
    append_ch(out, cap, &pos, '\n');
    snprintf(row, sizeof row, "\n共 %d 条动作（候选·待确认；导入后可在"
                             "「自定义 AI 动作」中编辑/删除）。\n\n", pkg->n);
    append_str(out, cap, &pos, row);
    for (i = 0; i < pkg->n; ++i) {
        const np_c3_action_t *a = &pkg->actions[i];
        snprintf(row, sizeof row, "## %d. %s\n- 轨道: %s · 上下文: %s · 输出: %s\n",
                 i + 1, a->name, np_c3_track_name(a->track),
                 np_c3_ctx_name(a->ctx), np_c3_out_name(a->out));
        append_str(out, cap, &pos, row);
        if (a->filetypes[0]) {
            snprintf(row, sizeof row, "- 文件类型: %s\n", a->filetypes);
            append_str(out, cap, &pos, row);
        }
        if (a->magic[0]) {
            snprintf(row, sizeof row, "- 魔数: %s\n", a->magic);
            append_str(out, cap, &pos, row);
        }
        append_str(out, cap, &pos, "- 指令: ");
        append_str(out, cap, &pos, a->inst);
        append_ch(out, cap, &pos, '\n');
        if (pos >= cap - 1) { out[0] = '\0'; return NP_C3_ERR_FULL; }
    }
    return NP_C3_OK;
}

/* ================================================== config.ini 元数据 == */

np_c3_status_t np_c3_meta_pack(const np_c3_action_t *act, char *out, size_t cap)
{
    size_t need;
    if (!act || !out || cap == 0) return NP_C3_ERR_ARG;
    if (strchr(act->filetypes, '|') || strchr(act->magic, '|'))
        return NP_C3_ERR_BAD;
    need = strlen(np_c3_track_name(act->track)) + 1 +
           strlen(act->filetypes) + 1 + strlen(act->magic) + 1 +
           strlen(np_c3_ctx_name(act->ctx)) + 1 +
           strlen(np_c3_out_name(act->out)) + 1;
    if (need > cap) return NP_C3_ERR_FULL;
    snprintf(out, cap, "%s|%s|%s|%s|%s",
             np_c3_track_name(act->track), act->filetypes, act->magic,
             np_c3_ctx_name(act->ctx), np_c3_out_name(act->out));
    return NP_C3_OK;
}

np_c3_status_t np_c3_meta_unpack(const char *s, np_c3_action_t *act)
{
    char buf[NP_C3_FILETYPES_CAP + NP_C3_MAGIC_CAP + NP_C3_NAME_CAP];
    char *seg[5];
    int nseg = 0;
    char *p;
    if (!s || !act) return NP_C3_ERR_ARG;
    memset(act, 0, sizeof *act);
    if (strlen(s) >= sizeof buf) return NP_C3_ERR_BAD;
    memcpy(buf, s, strlen(s) + 1);
    p = buf;
    seg[nseg++] = buf;
    for (; *p; ++p) {
        if (*p == '|') {
            *p = '\0';
            if (nseg >= 5) return NP_C3_ERR_BAD;
            seg[nseg++] = p + 1;
        }
    }
    if (nseg != 5) return NP_C3_ERR_BAD;
    act->track = np_c3_track_parse(seg[0]);
    act->ctx = np_c3_ctx_parse(seg[3]);
    act->out = np_c3_out_parse(seg[4]);
    if (act->track < 0 || act->ctx < 0 || act->out < 0) return NP_C3_ERR_BAD;
    if (strlen(seg[1]) >= sizeof act->filetypes ||
        strlen(seg[2]) >= sizeof act->magic)
        return NP_C3_ERR_BAD;
    snprintf(act->filetypes, sizeof act->filetypes, "%s", seg[1]);
    snprintf(act->magic, sizeof act->magic, "%s", seg[2]);
    return NP_C3_OK;
}
