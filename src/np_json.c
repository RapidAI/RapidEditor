#include "np_json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Deliberately small limits. A model response or an MCP tool result is not
 * a database dump; anything past these bounds is treated as malformed. */
#define NP_JSON_MAX_DEPTH   32
#define NP_JSON_MAX_NODES   8192
#define NP_JSON_MAX_STRING  (1u << 20)   /* 1 MiB per decoded string */
#define NP_JSON_MAX_INPUT   (16u << 20)  /* 16 MiB total document */

struct np_json {
    np_json_type_t type;
    bool           b;
    char          *text;        /* decoded string, or number/bool/null token */
    size_t         text_len;
    np_json_t    **items;       /* array elements */
    size_t         nitems;
    char         **keys;        /* object keys */
    np_json_t    **vals;        /* object values, parallel to keys */
    size_t         nprops;
};

typedef struct {
    const char *s;
    size_t      len;
    size_t      pos;
    int         depth;
    size_t      nodes;
    bool        failed;
    char       *err;
    size_t      err_cap;
} np_json_parser;

static void json_fail(np_json_parser *p, const char *msg) {
    if (p->failed) return;
    p->failed = true;
    if (p->err && p->err_cap) {
        size_t n = strlen(msg);
        if (n >= p->err_cap) n = p->err_cap - 1;
        memcpy(p->err, msg, n);
        p->err[n] = 0;
    }
}

static np_json_t *json_node_new(np_json_parser *p, np_json_type_t type) {
    if (p->failed) return NULL;
    if (++p->nodes > NP_JSON_MAX_NODES) {
        json_fail(p, "JSON 节点数超限");
        return NULL;
    }
    np_json_t *v = (np_json_t *)calloc(1, sizeof *v);
    if (!v) { json_fail(p, "内存不足"); return NULL; }
    v->type = type;
    return v;
}

static void json_skip_ws(np_json_parser *p) {
    while (p->pos < p->len) {
        char c = p->s[p->pos];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') p->pos++;
        else break;
    }
}

static bool json_at_end(const np_json_parser *p) {
    return p->pos >= p->len;
}

static char json_peek(const np_json_parser *p) {
    return p->pos < p->len ? p->s[p->pos] : 0;
}

static np_json_t *json_parse_value(np_json_parser *p);

/* Append one UTF-8 code point to a growing byte buffer. */
static bool json_put_utf8(char **buf, size_t *used, size_t *cap,
                          unsigned cp, np_json_parser *p) {
    size_t need = cp < 0x80 ? 1 : cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
    if (*used + need + 1 > *cap) {
        size_t next = *cap ? *cap * 2 : 32;
        while (next < *used + need + 1) next *= 2;
        if (next > NP_JSON_MAX_STRING + 1) next = NP_JSON_MAX_STRING + 1;
        if (next <= *cap) { json_fail(p, "JSON 字符串超限"); return false; }
        char *tmp = (char *)realloc(*buf, next);
        if (!tmp) { json_fail(p, "内存不足"); return false; }
        *buf = tmp;
        *cap = next;
    }
    char *o = *buf + *used;
    if (cp < 0x80) {
        o[0] = (char)cp;
    } else if (cp < 0x800) {
        o[0] = (char)(0xC0 | (cp >> 6));
        o[1] = (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        o[0] = (char)(0xE0 | (cp >> 12));
        o[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        o[2] = (char)(0x80 | (cp & 0x3F));
    } else {
        o[0] = (char)(0xF0 | (cp >> 18));
        o[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        o[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        o[3] = (char)(0x80 | (cp & 0x3F));
    }
    *used += need;
    (*buf)[*used] = 0;
    return true;
}

/* Raw UTF-8 bytes from the document are copied verbatim. Only \uXXXX
 * escapes need encoding; re-encoding an already-encoded byte corrupts it. */
static bool json_put_raw_byte(char **buf, size_t *used, size_t *cap,
                              unsigned char byte, np_json_parser *p) {
    if (*used + 2 > *cap) {
        size_t next = *cap ? *cap * 2 : 32;
        while (next < *used + 2) next *= 2;
        if (next > NP_JSON_MAX_STRING + 1) next = NP_JSON_MAX_STRING + 1;
        if (next <= *cap) { json_fail(p, "JSON 字符串超限"); return false; }
        char *tmp = (char *)realloc(*buf, next);
        if (!tmp) { json_fail(p, "内存不足"); return false; }
        *buf = tmp;
        *cap = next;
    }
    (*buf)[(*used)++] = (char)byte;
    (*buf)[*used] = 0;
    return true;
}

static unsigned json_hex4(np_json_parser *p) {
    unsigned cp = 0;
    if (p->pos + 4 > p->len) { json_fail(p, "JSON \\u 转义截断"); return 0; }
    for (int k = 0; k < 4; k++) {
        char c = p->s[p->pos++];
        cp <<= 4;
        if (c >= '0' && c <= '9') cp |= (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') cp |= (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') cp |= (unsigned)(c - 'A' + 10);
        else { json_fail(p, "JSON \\u 转义非法"); return 0; }
    }
    return cp;
}

/* Called with p->pos pointing at the opening quote. */
static bool json_parse_string(np_json_parser *p, char **out, size_t *out_len) {
    *out = NULL;
    *out_len = 0;
    if (json_peek(p) != '"') { json_fail(p, "JSON 字符串缺少引号"); return false; }
    p->pos++;

    char *buf = NULL;
    size_t used = 0, cap = 0;

    while (!json_at_end(p)) {
        unsigned char c = (unsigned char)p->s[p->pos++];
        if (c == '"') {
            if (!buf) {
                buf = (char *)malloc(1);
                if (!buf) { json_fail(p, "内存不足"); return false; }
            }
            buf[used] = 0;
            *out = buf;
            *out_len = used;
            return true;
        }
        if (c < 0x20) { json_fail(p, "JSON 字符串含控制字符"); goto bad; }
        if (c != '\\') {
            bool ok = c >= 0x80 ? json_put_raw_byte(&buf, &used, &cap, c, p)
                                : json_put_utf8(&buf, &used, &cap, c, p);
            if (!ok) goto bad;
            continue;
        }
        if (json_at_end(p)) { json_fail(p, "JSON 转义截断"); goto bad; }
        unsigned char e = (unsigned char)p->s[p->pos++];
        switch (e) {
            case '"':  if (!json_put_utf8(&buf, &used, &cap, '"', p)) goto bad; break;
            case '\\': if (!json_put_utf8(&buf, &used, &cap, '\\', p)) goto bad; break;
            case '/':  if (!json_put_utf8(&buf, &used, &cap, '/', p)) goto bad; break;
            case 'b':  if (!json_put_utf8(&buf, &used, &cap, '\b', p)) goto bad; break;
            case 'f':  if (!json_put_utf8(&buf, &used, &cap, '\f', p)) goto bad; break;
            case 'n':  if (!json_put_utf8(&buf, &used, &cap, '\n', p)) goto bad; break;
            case 'r':  if (!json_put_utf8(&buf, &used, &cap, '\r', p)) goto bad; break;
            case 't':  if (!json_put_utf8(&buf, &used, &cap, '\t', p)) goto bad; break;
            case 'u': {
                unsigned cp = json_hex4(p);
                if (p->failed) goto bad;
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    if (p->pos + 2 > p->len ||
                        p->s[p->pos] != '\\' || p->s[p->pos + 1] != 'u') {
                        json_fail(p, "JSON 高位代理缺少低位代理");
                        goto bad;
                    }
                    p->pos += 2;
                    unsigned lo = json_hex4(p);
                    if (p->failed) goto bad;
                    if (lo < 0xDC00 || lo > 0xDFFF) {
                        json_fail(p, "JSON 低位代理非法");
                        goto bad;
                    }
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                    json_fail(p, "JSON 孤立低位代理");
                    goto bad;
                }
                if (!json_put_utf8(&buf, &used, &cap, cp, p)) goto bad;
                break;
            }
            default:
                json_fail(p, "JSON 转义非法");
                goto bad;
        }
    }
    json_fail(p, "JSON 字符串未闭合");

bad:
    free(buf);
    return false;
}

static bool json_literal(np_json_parser *p, const char *word, bool bval,
                         np_json_t **out) {
    size_t n = strlen(word);
    if (p->pos + n > p->len || memcmp(p->s + p->pos, word, n)) {
        json_fail(p, "JSON 字面量非法");
        return false;
    }
    p->pos += n;
    np_json_t *v = json_node_new(p, NP_JSON_BOOL);
    if (!v) return false;
    v->b = bval;
    v->text = (char *)malloc(n + 1);
    if (!v->text) { json_fail(p, "内存不足"); np_json_free(v); return false; }
    memcpy(v->text, word, n + 1);
    v->text_len = n;
    *out = v;
    return true;
}

static np_json_t *json_parse_number(np_json_parser *p) {
    size_t start = p->pos;
    if (json_peek(p) == '-') p->pos++;
    if (json_at_end(p)) { json_fail(p, "JSON 数字截断"); return NULL; }
    if (json_peek(p) == '0') {
        p->pos++;
    } else if (json_peek(p) >= '1' && json_peek(p) <= '9') {
        while (!json_at_end(p) && p->s[p->pos] >= '0' && p->s[p->pos] <= '9') p->pos++;
    } else { json_fail(p, "JSON 数字非法"); return NULL; }
    if (!json_at_end(p) && json_peek(p) == '.') {
        p->pos++;
        if (json_at_end(p) || p->s[p->pos] < '0' || p->s[p->pos] > '9') {
            json_fail(p, "JSON 小数非法"); return NULL;
        }
        while (!json_at_end(p) && p->s[p->pos] >= '0' && p->s[p->pos] <= '9') p->pos++;
    }
    if (!json_at_end(p) && (json_peek(p) == 'e' || json_peek(p) == 'E')) {
        p->pos++;
        if (!json_at_end(p) && (json_peek(p) == '+' || json_peek(p) == '-')) p->pos++;
        if (json_at_end(p) || p->s[p->pos] < '0' || p->s[p->pos] > '9') {
            json_fail(p, "JSON 指数非法"); return NULL;
        }
        while (!json_at_end(p) && p->s[p->pos] >= '0' && p->s[p->pos] <= '9') p->pos++;
    }
    size_t n = p->pos - start;
    if (n > 63) { json_fail(p, "JSON 数字过长"); return NULL; }
    np_json_t *v = json_node_new(p, NP_JSON_NUMBER);
    if (!v) return NULL;
    v->text = (char *)malloc(n + 1);
    if (!v->text) { json_fail(p, "内存不足"); np_json_free(v); return NULL; }
    memcpy(v->text, p->s + start, n);
    v->text[n] = 0;
    v->text_len = n;
    return v;
}

static bool json_grow_ptrs(void ***arr, size_t *cap, size_t need) {
    if (need <= *cap) return true;
    size_t next = *cap ? *cap * 2 : 8;
    while (next < need) next *= 2;
    void **tmp = (void **)realloc(*arr, next * sizeof(void *));
    if (!tmp) return false;
    *arr = tmp;
    *cap = next;
    return true;
}

static np_json_t *json_parse_array(np_json_parser *p) {
    p->pos++;                       /* '[' */
    np_json_t *v = json_node_new(p, NP_JSON_ARRAY);
    if (!v) return NULL;
    size_t cap = 0;
    json_skip_ws(p);
    if (!json_at_end(p) && json_peek(p) == ']') { p->pos++; return v; }
    for (;;) {
        np_json_t *item = json_parse_value(p);
        if (!item) { np_json_free(v); return NULL; }
        if (!json_grow_ptrs((void ***)&v->items, &cap, v->nitems + 1)) {
            json_fail(p, "内存不足");
            np_json_free(item);
            np_json_free(v);
            return NULL;
        }
        v->items[v->nitems++] = item;
        json_skip_ws(p);
        if (json_at_end(p)) { json_fail(p, "JSON 数组未闭合"); np_json_free(v); return NULL; }
        char c = p->s[p->pos++];
        if (c == ']') return v;
        if (c != ',') { json_fail(p, "JSON 数组分隔符非法"); np_json_free(v); return NULL; }
        json_skip_ws(p);
    }
}

static np_json_t *json_parse_object(np_json_parser *p) {
    p->pos++;                       /* '{' */
    np_json_t *v = json_node_new(p, NP_JSON_OBJECT);
    if (!v) return NULL;
    size_t kcap = 0, vcap = 0;
    json_skip_ws(p);
    if (!json_at_end(p) && json_peek(p) == '}') { p->pos++; return v; }
    for (;;) {
        if (json_peek(p) != '"') {
            json_fail(p, "JSON 对象键缺少引号"); np_json_free(v); return NULL;
        }
        char *key = NULL;
        size_t key_len = 0;
        if (!json_parse_string(p, &key, &key_len)) { np_json_free(v); return NULL; }
        json_skip_ws(p);
        if (json_at_end(p) || json_peek(p) != ':') {
            free(key);
            json_fail(p, "JSON 对象缺少冒号"); np_json_free(v); return NULL;
        }
        p->pos++;
        np_json_t *val = json_parse_value(p);
        if (!val) { free(key); np_json_free(v); return NULL; }
        if (!json_grow_ptrs((void ***)&v->keys, &kcap, v->nprops + 1) ||
            !json_grow_ptrs((void ***)&v->vals, &vcap, v->nprops + 1)) {
            free(key); np_json_free(val); json_fail(p, "内存不足");
            np_json_free(v); return NULL;
        }
        v->keys[v->nprops] = key;
        v->vals[v->nprops] = val;
        v->nprops++;
        json_skip_ws(p);
        if (json_at_end(p)) { json_fail(p, "JSON 对象未闭合"); np_json_free(v); return NULL; }
        char c = p->s[p->pos++];
        if (c == '}') return v;
        if (c != ',') { json_fail(p, "JSON 对象分隔符非法"); np_json_free(v); return NULL; }
        json_skip_ws(p);
    }
}

static np_json_t *json_parse_value(np_json_parser *p) {
    if (p->failed) return NULL;
    if (++p->depth > NP_JSON_MAX_DEPTH) {
        json_fail(p, "JSON 嵌套过深");
        p->depth--;
        return NULL;
    }
    json_skip_ws(p);
    np_json_t *v = NULL;
    char c = json_peek(p);
    switch (c) {
        case '{': v = json_parse_object(p); break;
        case '[': v = json_parse_array(p); break;
        case '"': {
            char *s = NULL; size_t n = 0;
            if (!json_parse_string(p, &s, &n)) break;
            v = json_node_new(p, NP_JSON_STRING);
            if (!v) { free(s); break; }
            v->text = s;
            v->text_len = n;
            break;
        }
        case 't': json_literal(p, "true",  true,  &v); break;
        case 'f': json_literal(p, "false", false, &v); break;
        case 'n': {
            size_t n = 4;
            if (p->pos + n <= p->len && !memcmp(p->s + p->pos, "null", n)) {
                p->pos += n;
                v = json_node_new(p, NP_JSON_NULL);
                if (v) {
                    v->text = (char *)malloc(5);
                    if (!v->text) { json_fail(p, "内存不足"); np_json_free(v); v = NULL; }
                    else { memcpy(v->text, "null", 5); v->text_len = 4; }
                }
            } else json_fail(p, "JSON 字面量非法");
            break;
        }
        default:
            if (c == '-' || (c >= '0' && c <= '9')) v = json_parse_number(p);
            else json_fail(p, "JSON 值非法");
            break;
    }
    p->depth--;
    return v;
}

np_json_t *np_json_parse(const char *text, size_t len,
                         char *err, size_t err_cap) {
    if (err && err_cap) err[0] = 0;
    if (!text || !len) {
        if (err && err_cap) snprintf(err, err_cap, "JSON 输入为空");
        return NULL;
    }
    if (len > NP_JSON_MAX_INPUT) {
        if (err && err_cap) snprintf(err, err_cap, "JSON 输入过大");
        return NULL;
    }
    np_json_parser p;
    memset(&p, 0, sizeof p);
    p.s = text;
    p.len = len;
    p.err = err;
    p.err_cap = err_cap;

    np_json_t *v = json_parse_value(&p);
    if (!v || p.failed) {
        np_json_free(v);
        if (err && err_cap && !err[0])
            snprintf(err, err_cap, "JSON 解析失败");
        return NULL;
    }
    json_skip_ws(&p);
    if (p.pos != p.len) {
        np_json_free(v);
        if (err && err_cap) snprintf(err, err_cap, "JSON 末尾有多余内容");
        return NULL;
    }
    return v;
}

void np_json_free(np_json_t *v) {
    if (!v) return;
    for (size_t i = 0; i < v->nitems; i++) np_json_free(v->items[i]);
    for (size_t i = 0; i < v->nprops; i++) {
        free(v->keys[i]);
        np_json_free(v->vals[i]);
    }
    free(v->items);
    free(v->keys);
    free(v->vals);
    free(v->text);
    free(v);
}

np_json_type_t np_json_type(const np_json_t *v) {
    return v ? v->type : NP_JSON_NULL;
}

const np_json_t *np_json_get(const np_json_t *v, const char *key) {
    if (!v || v->type != NP_JSON_OBJECT || !key) return NULL;
    for (size_t i = 0; i < v->nprops; i++) {
        if (v->keys[i] && !strcmp(v->keys[i], key)) return v->vals[i];
    }
    return NULL;
}

size_t np_json_len(const np_json_t *v) {
    if (!v) return 0;
    return v->type == NP_JSON_ARRAY ? v->nitems :
           v->type == NP_JSON_OBJECT ? v->nprops : 0;
}

const np_json_t *np_json_at(const np_json_t *v, size_t i) {
    if (!v || v->type != NP_JSON_ARRAY || i >= v->nitems) return NULL;
    return v->items[i];
}

const np_json_t *np_json_value_at(const np_json_t *v, size_t i) {
    if (!v || v->type != NP_JSON_OBJECT || i >= v->nprops) return NULL;
    return v->vals[i];
}

const char *np_json_key_at(const np_json_t *v, size_t i) {
    if (!v || v->type != NP_JSON_OBJECT || i >= v->nprops) return NULL;
    return v->keys[i];
}

const char *np_json_str(const np_json_t *v) {
    if (!v || v->type == NP_JSON_ARRAY || v->type == NP_JSON_OBJECT ||
        v->type == NP_JSON_NULL) return NULL;
    return v->text ? v->text : "";
}

size_t np_json_str_len(const np_json_t *v) {
    if (!v || v->type == NP_JSON_ARRAY || v->type == NP_JSON_OBJECT) return 0;
    return v->text_len;
}

bool np_json_bool(const np_json_t *v, bool *out) {
    if (!out || !v || v->type != NP_JSON_BOOL) return false;
    *out = v->b;
    return true;
}

void np_json_escape(const char *s, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (!s) { out[0] = 0; return; }
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p && o + 6 < cap; ++p) {
        unsigned char c = *p;
        if (c == '"') { memcpy(out + o, "\\\"", 2); o += 2; }
        else if (c == '\\') { memcpy(out + o, "\\\\", 2); o += 2; }
        else if (c == '\n') { memcpy(out + o, "\\n", 2); o += 2; }
        else if (c == '\r') { memcpy(out + o, "\\r", 2); o += 2; }
        else if (c == '\t') { memcpy(out + o, "\\t", 2); o += 2; }
        else if (c < 0x20) out[o++] = ' ';
        else out[o++] = (char)c;
    }
    out[o] = 0;
}
