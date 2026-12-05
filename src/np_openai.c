#include "np_openai.h"
#include "np_net.h"
#include "np_json.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool np_openai_json_get_string(const char *json, const char *key,
                               char *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = 0;
    if (!json || !key) return false;

    np_json_t *doc = np_json_parse(json, strlen(json), NULL, 0);
    if (!doc) return false;

    const np_json_t *v = np_json_get(doc, key);
    if (!v) { np_json_free(doc); return false; }

    const char *text = np_json_str(v);
    if (!text) { np_json_free(doc); return false; }

    size_t n = strlen(text);
    if (n >= cap) n = cap - 1;
    memcpy(out, text, n);
    out[n] = 0;
    np_json_free(doc);
    return n > 0;
}

static void json_escape(const char *s, char *out, size_t cap) {
    size_t o = 0;
    if (!s) s = "";
    for (const char *p = s; *p && o + 6 < cap; p++) {
        switch (*p) {
            case '"': memcpy(out + o, "\\\"", 2); o += 2; break;
            case '\\': memcpy(out + o, "\\\\", 2); o += 2; break;
            case '\n': memcpy(out + o, "\\n", 2); o += 2; break;
            case '\r': memcpy(out + o, "\\r", 2); o += 2; break;
            case '\t': memcpy(out + o, "\\t", 2); o += 2; break;
            default: out[o++] = *p; break;
        }
    }
    out[o] = 0;
}

/* Normalize a base URL: trim, add https scheme, strip trailing slashes and a
 * trailing /v1 so we can append /v1/chat/completions ourselves. */
static void normalize_base(const char *in, char *out, size_t cap) {
    if (!out || cap == 0) return;
    /* trim spaces */
    const char *s = in ? in : "";
    while (*s == ' ' || *s == '\t') s++;
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '/')) n--;
    if (n >= 3 && !strncmp(s + n - 3, "/v1", 3)) n -= 3;
    if (n == 0 || n >= cap) { out[0] = 0; return; }
    char tmp[512];
    if (n >= sizeof tmp) { out[0] = 0; return; }
    memcpy(tmp, s, n); tmp[n] = 0;
    if (strncmp(tmp, "http://", 7) && strncmp(tmp, "https://", 8))
        snprintf(out, cap, "https://%s", tmp);
    else
        snprintf(out, cap, "%s", tmp);
}

/* Optional sampling parameters; zero = omit from the JSON body. */
static float g_temperature = 0.f;
static int   g_max_tokens = 0;

void np_openai_set_params(float temperature, int max_tokens) {
    g_temperature = temperature;
    g_max_tokens = max_tokens;
}

/* Append sampling params when configured. Must be called with extra body
 * headroom (>= 64 bytes) reserved by the caller. */
static void write_params_ex(char *body, size_t cap,
                            float temperature, int max_tokens) {
    size_t o = strlen(body);
    if (temperature > 0.f)
        o += (size_t)snprintf(body + o, cap - o, "\"temperature\":%.2f,",
                              (double)temperature);
    if (max_tokens > 0)
        o += (size_t)snprintf(body + o, cap - o, "\"max_tokens\":%d,",
                              max_tokens);
}

static void write_params(char *body, size_t cap, size_t *used) {
    write_params_ex(body, cap, g_temperature, g_max_tokens);
    (void)used;
}

bool np_openai_chat_ex(const char *base_url, const char *api_key,
                       const char *model, const char *prompt,
                       float temperature, int max_tokens, int timeout_sec,
                       char *out, size_t out_cap,
                       char *err, size_t err_cap) {
    if (out && out_cap) out[0] = 0;
    if (err && err_cap) err[0] = 0;
    if (!base_url || !model || !prompt || !out || !out_cap) {
        if (err && err_cap) snprintf(err, err_cap, "参数缺失");
        return false;
    }
    char base[512];
    normalize_base(base_url, base, sizeof base);
    if (!base[0]) {
        if (err && err_cap) snprintf(err, err_cap, "服务地址无效");
        return false;
    }

    size_t esc_cap = strlen(prompt) * 6 + 64;
    char *escaped = (char *)malloc(esc_cap);
    if (!escaped) {
        if (err && err_cap) snprintf(err, err_cap, "内存不足");
        return false;
    }
    json_escape(prompt, escaped, esc_cap);
    size_t body_cap = strlen(escaped) + strlen(model) + 384;
    char *body = (char *)malloc(body_cap);
    if (!body) {
        free(escaped);
        if (err && err_cap) snprintf(err, err_cap, "内存不足");
        return false;
    }
    snprintf(body, body_cap, "{\"model\":\"%s\",\"stream\":false,", model);
    write_params_ex(body, body_cap, temperature, max_tokens);
    size_t bo = strlen(body);
    snprintf(body + bo, body_cap - bo,
             "\"messages\":[{\"role\":\"user\",\"content\":\"%s\"}]}",
             escaped);
    free(escaped);

    char url[1200];
    snprintf(url, sizeof url, "%s/v1/chat/completions", base);

    np_net_opts opts;
    memset(&opts, 0, sizeof opts);
    if (err) { opts.err = err; opts.err_cap = err_cap; }
    opts.timeout_sec = timeout_sec > 0 ? timeout_sec : 120;
    int status = 0;
    char *resp = np_net_post_json(url, api_key && api_key[0] ? api_key : NULL,
                                  body, &opts, &status);
    free(body);
    if (!resp) {
        if (err && err_cap && !err[0])
            snprintf(err, err_cap, "LLM 服务请求失败（HTTP %d）", status);
        return false;
    }
    /* Walk choices[0].message.content structurally. The old strstr-based
     * extractor took the first "content" anywhere in the response, which
     * picked up text inside the answer when the model discussed JSON. */
    bool ok = false;
    np_json_t *doc = np_json_parse(resp, strlen(resp), NULL, 0);
    if (doc) {
        const np_json_t *choices = np_json_get(doc, "choices");
        const np_json_t *first = np_json_at(choices, 0);
        const np_json_t *msg = np_json_get(first, "message");
        const np_json_t *content = np_json_get(msg, "content");
        const char *text = np_json_str(content);
        if (text) {
            size_t n = strlen(text);
            if (n >= out_cap) n = out_cap - 1;
            memcpy(out, text, n);
            out[n] = 0;
            ok = out[0] != 0;
        }
        np_json_free(doc);
    }
    if (!ok && err && err_cap)
        snprintf(err, err_cap, "LLM 服务未返回文本内容（HTTP %d）", status);
    free(resp);
    return ok;
}

bool np_openai_chat(const char *base_url, const char *api_key,
                    const char *model, const char *prompt,
                    char *out, size_t out_cap,
                    char *err, size_t err_cap) {
    return np_openai_chat_ex(base_url, api_key, model, prompt,
                             g_temperature, g_max_tokens, 120,
                             out, out_cap, err, err_cap);
}

/* ---- Streaming SSE chat completions ---------------------------------- */

typedef struct np_sse_state {
    char *out;
    size_t cap, used;
    char line[16384];
    size_t line_len;
    volatile bool *cancel;
    np_llm_delta_cb on_delta;
    void *user;
    bool done, truncated;
    /* tool_calls deltas are fragmented across SSE lines; bucket by index */
    np_llm_tool_call_t *calls;      /* borrowed from the caller */
    size_t calls_cap;
    size_t ncalls;
    bool   call_slot[NP_LLM_MSG_MAX_CALLS];
    bool   calls_truncated;
} np_sse_state;

static bool np_sse_append(np_sse_state *s, const char *text) {
    size_t n = strlen(text);
    if (!n) return true;
    if (s->used + n + 1 > s->cap) {
        n = s->cap > s->used + 1 ? s->cap - s->used - 1 : 0;
        s->truncated = true;
    }
    if (!n) return false;
    memcpy(s->out + s->used, text, n);
    s->used += n;
    s->out[s->used] = 0;
    if (s->on_delta) return s->on_delta(text, n, s->user);
    return true;
}

static bool np_sse_line(np_sse_state *s, const char *line) {
    const char *p = line;
    while (*p == ' ' || *p == '\t') p++;
    if (!strncmp(p, "data:", 5)) {
        p += 5;
        while (*p == ' ' || *p == '\t') p++;
    } else if (*p != '{') {
        return true;                 /* comments / keepalive */
    }
    if (!strcmp(p, "[DONE]")) { s->done = true; return true; }
    if (*p != '{') return true;
    char delta[16384];
    delta[0] = 0;
    np_json_t *doc = np_json_parse(p, strlen(p), NULL, 0);
    if (!doc) return true;              /* keepalive / non-JSON line */

    const np_json_t *choices = np_json_get(doc, "choices");
    const np_json_t *first = np_json_at(choices, 0);
    const np_json_t *d = np_json_get(first, "delta");

    const char *text = np_json_str(np_json_get(d, "content"));
    if (text) {
        size_t n = strlen(text);
        if (n >= sizeof delta) n = sizeof delta - 1;
        memcpy(delta, text, n);
        delta[n] = 0;
    }

    /* Accumulate tool_calls by `index`. OpenAI streams a fragment of
     * `function.arguments` per line; concatenating them here is what makes
     * streaming tool calls usable at all. */
    const np_json_t *tcs = np_json_get(d, "tool_calls");
    size_t ntc = np_json_type(tcs) == NP_JSON_ARRAY ? np_json_len(tcs) : 0;
    for (size_t i = 0; i < ntc && s->calls && s->calls_cap; i++) {
        const np_json_t *tc = np_json_at(tcs, i);
        const np_json_t *idxv = np_json_get(tc, "index");
        const char *idxs = np_json_str(idxv);
        size_t slot = idxs && idxs[0] ? (size_t)atoi(idxs) : i;
        if (slot >= s->calls_cap || slot >= NP_LLM_MSG_MAX_CALLS) {
            s->calls_truncated = true;
            continue;
        }
        if (!s->call_slot[slot]) {
            s->call_slot[slot] = true;
            s->ncalls++;
            s->calls[slot].id[0] = 0;
            s->calls[slot].name[0] = 0;
            s->calls[slot].arguments[0] = 0;
        }
        const np_json_t *fn = np_json_get(tc, "function");
        const char *id = np_json_str(np_json_get(tc, "id"));
        const char *name = np_json_str(np_json_get(fn, "name"));
        const char *args = np_json_str(np_json_get(fn, "arguments"));
        if (id && id[0]) snprintf(s->calls[slot].id, sizeof s->calls[0].id, "%s", id);
        if (name && name[0]) snprintf(s->calls[slot].name, sizeof s->calls[0].name, "%s", name);
        if (args && args[0]) {
            size_t have = strlen(s->calls[slot].arguments);
            size_t add = strlen(args);
            size_t cap = sizeof s->calls[0].arguments;
            if (have + add >= cap) {
                s->calls_truncated = true;
                add = cap - have - 1;
            }
            memcpy(s->calls[slot].arguments + have, args, add);
            s->calls[slot].arguments[have + add] = 0;
        }
    }
    np_json_free(doc);
    if (!delta[0]) return true;
    return np_sse_append(s, delta);
}

static bool np_sse_chunk_cb(const char *chunk, size_t len, void *user) {
    np_sse_state *s = (np_sse_state *)user;
    for (size_t i = 0; i < len; i++) {
        if (s->cancel && *s->cancel) return false;
        char c = chunk[i];
        if (c == '\n') {
            s->line[s->line_len] = 0;
            bool keep = np_sse_line(s, s->line);
            s->line_len = 0;
            if (!keep) return false;
        } else if (c != '\r') {
            if (s->line_len + 1 >= sizeof s->line) {
                s->line_len = 0;      /* malformed oversized line: drop it */
                s->truncated = true;
            } else {
                s->line[s->line_len++] = c;
            }
        }
    }
    return true;
}

static bool chat_stream_impl(const char *base_url, const char *endpoint,
                             const char *api_key, const char *model,
                             const char *prompt, char *out, size_t out_cap,
                             np_llm_tool_call_t *out_calls, size_t *out_ncalls,
                             char *err, size_t err_cap, volatile bool *cancel,
                             np_llm_delta_cb on_delta, void *user) {
    if (out && out_cap) out[0] = 0;
    size_t call_cap = out_ncalls ? *out_ncalls : 0;
    if (out_ncalls) *out_ncalls = 0;
    if (err && err_cap) err[0] = 0;
    if (!base_url || !model || !prompt || !out || !out_cap) {
        if (err && err_cap) snprintf(err, err_cap, "参数缺失");
        return false;
    }
    char base[512];
    normalize_base(base_url, base, sizeof base);
    if (!base[0]) {
        if (err && err_cap) snprintf(err, err_cap, "服务地址无效");
        return false;
    }
    size_t esc_cap = strlen(prompt) * 6 + 64;
    char *escaped = (char *)malloc(esc_cap);
    if (!escaped) {
        if (err && err_cap) snprintf(err, err_cap, "内存不足");
        return false;
    }
    json_escape(prompt, escaped, esc_cap);
    size_t body_cap = strlen(escaped) + strlen(model) + 384;
    char *body = (char *)malloc(body_cap);
    if (!body) {
        free(escaped);
        if (err && err_cap) snprintf(err, err_cap, "内存不足");
        return false;
    }
    snprintf(body, body_cap, "{\"model\":\"%s\",\"stream\":true,", model);
    write_params(body, body_cap, NULL);
    size_t bo = strlen(body);
    snprintf(body + bo, body_cap - bo,
             "\"messages\":[{\"role\":\"user\",\"content\":\"%s\"}]}",
             escaped);
    free(escaped);

    char url[1200];
    /* endpoint must be an absolute path starting with '/' — reject anything
     * else so a provider string can never turn this into an open redirect. */
    const char *ep = (endpoint && *endpoint) ? endpoint : "/v1/chat/completions";
    if (ep[0] != '/' || strstr(ep, "://")) {
        if (err && err_cap) snprintf(err, err_cap, "端点路径无效");
        free(body);
        return false;
    }
    snprintf(url, sizeof url, "%s%s", base, ep);
    np_net_opts opts;
    memset(&opts, 0, sizeof opts);
    if (err) { opts.err = err; opts.err_cap = err_cap; }
    opts.cancel = cancel;
    opts.timeout_sec = 180;

    np_sse_state st;
    memset(&st, 0, sizeof st);
    st.out = out; st.cap = out_cap;
    st.cancel = cancel; st.on_delta = on_delta; st.user = user;
    st.calls = out_calls;
    st.calls_cap = out_calls ? call_cap : 0;

    int status = 0;
    bool ok = np_net_post_json_stream(url,
                                      api_key && api_key[0] ? api_key : NULL,
                                      body, &opts, &status, np_sse_chunk_cb, &st);
    free(body);
    /* Truncation must be reported before the generic failure branch: the
     * partial text is valid, and calling it "cancelled" hides the real cause. */
    if (st.truncated && err && err_cap)
        snprintf(err, err_cap, "输出超过 %zu 字节，已保留前部内容", out_cap);
    else if (!ok && err && err_cap && !err[0]) {
        if (cancel && *cancel) snprintf(err, err_cap, "已停止");
        else snprintf(err, err_cap, "LLM 服务请求失败（HTTP %d）", status);
    }
    /* Copy accumulated tool calls out in index order. */
    if (out_ncalls) {
        size_t written = 0;
        size_t cap = out_calls ? call_cap : 0;
        for (size_t i = 0; i < st.calls_cap && i < NP_LLM_MSG_MAX_CALLS && written < cap; i++) {
            if (!st.call_slot[i]) continue;
            out_calls[written++] = st.calls[i];
        }
        *out_ncalls = written;
    }
    if (st.calls_truncated && err && err_cap && !err[0])
        snprintf(err, err_cap, "工具调用片段超限，已截断");
    if (!out[0] && !(out_ncalls && *out_ncalls) && ok && err && err_cap && !err[0])
        snprintf(err, err_cap, "LLM 服务未返回文本内容（HTTP %d）", status);
    /* A truncated stream still carries valid text: report it as a partial
     * success so the UI offers the received content for review, with the
     * truncation reason already written into err. A genuine cancel returns
     * ok == false from the HTTP layer and is still reported as a failure. */
    return ok && (out[0] || (out_ncalls && *out_ncalls));
}

bool np_openai_chat_stream(const char *base_url, const char *api_key,
                           const char *model, const char *prompt,
                           char *out, size_t out_cap,
                           char *err, size_t err_cap,
                           volatile bool *cancel,
                           np_llm_delta_cb on_delta, void *user) {
    return chat_stream_impl(base_url, "/v1/chat/completions", api_key, model,
                            prompt, out, out_cap, NULL, NULL,
                            err, err_cap, cancel, on_delta, user);
}

bool np_openai_chat_stream_url(const char *base_url, const char *endpoint,
                               const char *api_key, const char *model,
                               const char *prompt, char *out, size_t out_cap,
                               char *err, size_t err_cap, volatile bool *cancel,
                               np_llm_delta_cb on_delta, void *user) {
    return chat_stream_impl(base_url, endpoint, api_key, model, prompt,
                            out, out_cap, NULL, NULL,
                            err, err_cap, cancel, on_delta, user);
}

bool np_openai_chat_stream_tools(const char *base_url, const char *api_key,
                                 const char *model, const char *prompt,
                                 char *out, size_t out_cap,
                                 np_llm_tool_call_t *out_calls,
                                 size_t *out_ncalls,
                                 char *err, size_t err_cap,
                                 volatile bool *cancel,
                                 np_llm_delta_cb on_delta, void *user) {
    if (out_ncalls && *out_ncalls && !out_calls) {
        if (err && err_cap) snprintf(err, err_cap, "参数缺失");
        return false;
    }
    return chat_stream_impl(base_url, "/v1/chat/completions", api_key, model,
                            prompt, out, out_cap, out_calls, out_ncalls,
                            err, err_cap, cancel, on_delta, user);
}

int np_openai_list_models(const char *base_url, const char *api_key,
                          char *out_csv, size_t cap,
                          char *err, size_t err_cap) {
    if (out_csv && cap) out_csv[0] = 0;
    if (err && err_cap) err[0] = 0;
    if (!base_url || !out_csv || !cap) {
        if (err && err_cap) snprintf(err, err_cap, "参数缺失");
        return -1;
    }
    char base[512];
    normalize_base(base_url, base, sizeof base);
    if (!base[0]) {
        if (err && err_cap) snprintf(err, err_cap, "服务地址无效");
        return -1;
    }
    char url[1200];
    snprintf(url, sizeof url, "%s/v1/models", base);
    np_net_opts opts;
    memset(&opts, 0, sizeof opts);
    if (err) { opts.err = err; opts.err_cap = err_cap; }
    opts.timeout_sec = 30;
    int status = 0;
    char *resp = np_net_get_json(url, api_key && api_key[0] ? api_key : NULL,
                                 &opts, &status);
    if (!resp) {
        if (err && err_cap && !err[0])
            snprintf(err, err_cap, "获取模型列表失败（HTTP %d）", status);
        return -1;
    }
    /* Only models inside the "data" array count. Some gateways add a
     * top-level "id" (request id) or metadata ids; scanning the raw text
     * would offer fake model choices. */
    int count = 0;
    size_t o = 0;
    np_json_t *doc = np_json_parse(resp, strlen(resp), NULL, 0);
    if (doc) {
        const np_json_t *data = np_json_get(doc, "data");
        size_t n = np_json_len(data);
        for (size_t i = 0; i < n; i++) {
            const np_json_t *item = np_json_at(data, i);
            const char *id = np_json_str(np_json_get(item, "id"));
            if (!id || !id[0]) continue;
            size_t idlen = strlen(id);
            if (o + idlen + 2 >= cap) break;
            if (count > 0) out_csv[o++] = ',';
            memcpy(out_csv + o, id, idlen);
            o += idlen;
            out_csv[o] = 0;
            count++;
        }
        np_json_free(doc);
    }
    free(resp);
    if (count == 0 && err && err_cap)
        snprintf(err, err_cap, "服务未返回模型列表（HTTP %d）", status);
    return count == 0 ? -1 : count;
}

/* ---- Tool calling ------------------------------------------------------ */

typedef struct {
    char  *s;
    size_t len, cap;
    bool   ok;
} np_tools_buf;

static void tb_ensure(np_tools_buf *b, size_t extra) {
    if (!b->ok) return;
    if (b->len + extra + 1 <= b->cap) return;
    size_t next = b->cap ? b->cap : 4096;
    while (next < b->len + extra + 1) {
        if (next > (size_t)1 << 28) { b->ok = false; return; }
        next *= 2;
    }
    char *p = (char *)realloc(b->s, next);
    if (!p) { b->ok = false; return; }
    b->s = p;
    b->cap = next;
}

static void tb_raw(np_tools_buf *b, const char *s) {
    size_t n = strlen(s);
    tb_ensure(b, n);
    if (!b->ok) return;
    memcpy(b->s + b->len, s, n);
    b->len += n;
    b->s[b->len] = 0;
}

/* Append a JSON string literal, escaping control characters and quotes. */
static void tb_str(np_tools_buf *b, const char *s) {
    if (!s) s = "";
    tb_ensure(b, 2);
    if (!b->ok) return;
    b->s[b->len++] = '"';
    b->s[b->len] = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        char esc[8];
        switch (*p) {
            case '"':  tb_raw(b, "\\\""); break;
            case '\\': tb_raw(b, "\\\\"); break;
            case '\n': tb_raw(b, "\\n"); break;
            case '\r': tb_raw(b, "\\r"); break;
            case '\t': tb_raw(b, "\\t"); break;
            default:
                if (*p < 0x20) {
                    snprintf(esc, sizeof esc, "\\u%04x", (unsigned)*p);
                    tb_raw(b, esc);
                } else {
                    tb_ensure(b, 1);
                    if (!b->ok) return;
                    b->s[b->len++] = (char)*p;
                    b->s[b->len] = 0;
                }
                break;
        }
    }
    tb_ensure(b, 1);
    if (!b->ok) return;
    b->s[b->len++] = '"';
    b->s[b->len] = 0;
}

static bool tools_build_body(const char *model,
                             const np_llm_message_t *msgs, size_t nmsgs,
                             const np_llm_tool_t *tools, size_t ntools,
                             char **out_body, char *err, size_t err_cap) {
    np_tools_buf b;
    memset(&b, 0, sizeof b);
    b.ok = true;
    tb_raw(&b, "{\"model\":");
    tb_str(&b, model);
    tb_raw(&b, ",\"stream\":false,");
    /* Sampling params appended directly to keep the dynamic buffer
     * authoritative (write_params_ex targets a caller-owned fixed buffer). */
    if (g_temperature > 0.f) {
        char tmp[64];
        snprintf(tmp, sizeof tmp, "\"temperature\":%.2f,", (double)g_temperature);
        tb_raw(&b, tmp);
    }
    if (g_max_tokens > 0) {
        char tmp[64];
        snprintf(tmp, sizeof tmp, "\"max_tokens\":%d,", g_max_tokens);
        tb_raw(&b, tmp);
    }

    tb_raw(&b, "\"messages\":[");
    for (size_t i = 0; i < nmsgs; i++) {
        const np_llm_message_t *m = &msgs[i];
        if (i) tb_raw(&b, ",");
        tb_raw(&b, "{\"role\":");
        tb_str(&b, m->role);
        if (!strcmp(m->role, "tool")) {
            tb_raw(&b, ",\"tool_call_id\":");
            tb_str(&b, m->tool_call_id);
            tb_raw(&b, ",\"content\":");
            tb_str(&b, m->content);
        } else if (m->ncalls) {
            /* Assistant message that requested tools: content must be null. */
            tb_raw(&b, ",\"content\":null,\"tool_calls\":[");
            for (size_t k = 0; k < m->ncalls && k < NP_LLM_MSG_MAX_CALLS; k++) {
                if (k) tb_raw(&b, ",");
                const np_llm_tool_call_t *c = &m->calls[k];
                tb_raw(&b, "{\"id\":");
                tb_str(&b, c->id);
                tb_raw(&b, ",\"type\":\"function\",\"function\":{\"name\":");
                tb_str(&b, c->name);
                tb_raw(&b, ",\"arguments\":");
                tb_str(&b, c->arguments);
                tb_raw(&b, "}}");
            }
            tb_raw(&b, "]");
        } else {
            tb_raw(&b, ",\"content\":");
            tb_str(&b, m->content);
        }
        tb_raw(&b, "}");
    }
    tb_raw(&b, "]");

    if (ntools) {
        tb_raw(&b, ",\"tools\":[");
        for (size_t i = 0; i < ntools; i++) {
            if (i) tb_raw(&b, ",");
            const np_llm_tool_t *t = &tools[i];
            tb_raw(&b, "{\"type\":\"function\",\"function\":{\"name\":");
            tb_str(&b, t->name);
            tb_raw(&b, ",\"description\":");
            tb_str(&b, t->description);
            tb_raw(&b, ",\"parameters\":");
            tb_raw(&b, t->parameters_json[0] ? t->parameters_json : "{}");
            tb_raw(&b, "}}");
        }
        tb_raw(&b, "]");
    }
    tb_raw(&b, "}");

    if (!b.ok || !b.s) {
        free(b.s);
        if (err && err_cap) snprintf(err, err_cap, "构造工具请求失败");
        return false;
    }
    *out_body = b.s;
    return true;
}

static bool tools_parse_response(const char *resp, int status,
                                 np_llm_tool_call_t *out_calls,
                                 size_t *out_ncalls,
                                 char *out_text, size_t out_cap,
                                 char *err, size_t err_cap) {
    size_t cap = out_ncalls ? *out_ncalls : 0;
    if (out_ncalls) *out_ncalls = 0;
    if (out_text && out_cap) out_text[0] = 0;

    np_json_t *doc = np_json_parse(resp, strlen(resp), NULL, 0);
    if (!doc) {
        if (err && err_cap)
            snprintf(err, err_cap, "LLM 响应不是合法 JSON（HTTP %d）", status);
        return false;
    }
    const np_json_t *choices = np_json_get(doc, "choices");
    const np_json_t *first = np_json_at(choices, 0);
    const np_json_t *msg = np_json_get(first, "message");
    if (!msg) {
        np_json_free(doc);
        if (err && err_cap) snprintf(err, err_cap, "LLM 响应无 message（HTTP %d）", status);
        return false;
    }

    const char *text = np_json_str(np_json_get(msg, "content"));
    if (text) {
        size_t n = strlen(text);
        if (out_text && out_cap) {
            if (n >= out_cap) n = out_cap - 1;
            memcpy(out_text, text, n);
            out_text[n] = 0;
        }
    }

    const np_json_t *calls = np_json_get(msg, "tool_calls");
    size_t nc = calls && np_json_type(calls) == NP_JSON_ARRAY ? np_json_len(calls) : 0;
    if (nc > cap) nc = cap;
    for (size_t i = 0; i < nc; i++) {
        const np_json_t *c = np_json_at(calls, i);
        const np_json_t *fn = np_json_get(c, "function");
        const char *id = np_json_str(np_json_get(c, "id"));
        const char *name = np_json_str(np_json_get(fn, "name"));
        const char *args = np_json_str(np_json_get(fn, "arguments"));
        if (!id || !name || !args) continue;
        np_llm_tool_call_t *o = &out_calls[i];
        snprintf(o->id, sizeof o->id, "%s", id);
        snprintf(o->name, sizeof o->name, "%s", name);
        snprintf(o->arguments, sizeof o->arguments, "%s", args);
        (*out_ncalls)++;
    }
    bool got_text = text && text[0];
    bool ok = *out_ncalls > 0 || got_text;
    np_json_free(doc);
    if (!ok && err && err_cap)
        snprintf(err, err_cap, "LLM 未返回文本或工具调用（HTTP %d）", status);
    return ok;
}

bool np_openai_chat_tools_ex(const char *base_url, const char *api_key,
                             const char *model,
                             const np_llm_message_t *msgs, size_t nmsgs,
                             const np_llm_tool_t *tools, size_t ntools,
                             np_llm_tool_call_t *out_calls, size_t *out_ncalls,
                             char *out_text, size_t out_cap,
                             char *err, size_t err_cap) {
    if (err && err_cap) err[0] = 0;
    if (out_text && out_cap) out_text[0] = 0;
    if (!base_url || !model || !msgs || !nmsgs ||
        (ntools && !tools) || (out_ncalls && *out_ncalls && !out_calls)) {
        if (err && err_cap) snprintf(err, err_cap, "参数缺失");
        return false;
    }
    char base[512];
    normalize_base(base_url, base, sizeof base);
    if (!base[0]) {
        if (err && err_cap) snprintf(err, err_cap, "服务地址无效");
        return false;
    }
    char *body = NULL;
    if (!tools_build_body(model, msgs, nmsgs, tools, ntools, &body, err, err_cap))
        return false;

    char url[1200];
    snprintf(url, sizeof url, "%s/v1/chat/completions", base);
    np_net_opts opts;
    memset(&opts, 0, sizeof opts);
    if (err) { opts.err = err; opts.err_cap = err_cap; }
    opts.timeout_sec = 120;
    int status = 0;
    char *resp = np_net_post_json(url, api_key && api_key[0] ? api_key : NULL,
                                  body, &opts, &status);
    free(body);
    if (!resp) {
        if (err && err_cap && !err[0])
            snprintf(err, err_cap, "LLM 工具请求失败（HTTP %d）", status);
        return false;
    }
    bool ok = tools_parse_response(resp, status, out_calls, out_ncalls,
                                   out_text, out_cap, err, err_cap);
    free(resp);
    return ok;
}

bool np_openai_chat_tools(const char *base_url, const char *api_key,
                          const char *model, const char *prompt,
                          const np_llm_tool_t *tools, size_t ntools,
                          np_llm_tool_call_t *out_calls, size_t *out_ncalls,
                          char *out_text, size_t out_cap,
                          char *err, size_t err_cap) {
    if (!prompt) {
        if (err && err_cap) snprintf(err, err_cap, "参数缺失");
        return false;
    }
    np_llm_message_t msg;
    memset(&msg, 0, sizeof msg);
    snprintf(msg.role, sizeof msg.role, "user");
    snprintf(msg.content, sizeof msg.content, "%s", prompt);
    return np_openai_chat_tools_ex(base_url, api_key, model, &msg, 1,
                                   tools, ntools, out_calls, out_ncalls,
                                   out_text, out_cap, err, err_cap);
}
