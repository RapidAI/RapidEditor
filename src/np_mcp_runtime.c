/* np_mcp_runtime.c - connect discovered MCP tools to the AI tool plane. */
#include "np_mcp_runtime.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NP_MCP_RT_MAX_BINDINGS ((size_t)NP_MCP_MAX_SERVERS * (size_t)NP_MCP_MAX_TOOLS)

typedef struct {
    np_mcp_runtime_t *rt;      /* borrowed */
    char              id[128];
    char              server[64];
    char              tool[80];
    bool              active;
} np_mcp_exec_ctx_t;

struct np_mcp_runtime {
    np_mcp_store_t    *store;   /* borrowed */
    np_registry_t     *reg;     /* borrowed */
    np_agent_loop_t   *loop;    /* borrowed */
    np_mcp_transport_fn transport;
    np_mcp_secret_fn    resolve;
    void               *user;
    np_mcp_exec_ctx_t  *ctxs;
    size_t              nctx;
};

static void cpy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    size_t i = 0;
    if (src) {
        for (; i + 1 < cap && src[i]; ++i) dst[i] = src[i];
    }
    dst[i] = 0;
}

/* Case-insensitive whole-word match. Every keyword list below is lowercase. */
static bool has_word(const char *text, const char *word) {
    if (!text || !word || !*text) return false;
    size_t n = strlen(word), tlen = strlen(text);
    if (n == 0 || n > tlen) return false;
    for (size_t i = 0; i + n <= tlen; ++i) {
        size_t j = 0;
        for (; j < n; ++j)
            if (tolower((unsigned char)text[i + j]) != word[j]) break;
        if (j != n) continue;
        char before = i ? text[i - 1] : 0;
        char after = text[i + n];
        bool left = !(isalnum((unsigned char)before) || before == '_');
        bool right = !(isalnum((unsigned char)after) || after == '_');
        if (left && right) return true;
    }
    return false;
}

static bool has_any(const char *text, const char *const *words, size_t nwords) {
    for (size_t i = 0; i < nwords; ++i)
        if (has_word(text, words[i])) return true;
    return false;
}

static bool is_id_char(char c) {
    return isalnum((unsigned char)c) || c == '_' || c == '.' || c == '-';
}

static bool valid_id_part(const char *s, size_t cap) {
    if (!s || !*s || strlen(s) >= cap) return false;
    for (const char *p = s; *p; ++p)
        if (!is_id_char(*p)) return false;
    return true;
}

bool np_mcp_runtime_derive(const np_mcp_server_t *srv,
                           const np_mcp_tool_t *tool,
                           np_tool_desc_t *out_desc) {
    if (!srv || !tool || !out_desc) return false;
    if (!valid_id_part(srv->name, sizeof srv->name)) return false;
    if (!valid_id_part(tool->name, sizeof tool->name)) return false;

    char name[80], desc[240];
    np_mcp_sanitize(tool->name, name, sizeof name);
    np_mcp_sanitize(tool->description, desc, sizeof desc);
    if (!valid_id_part(name, sizeof name)) return false;
    /* The qualified id must fit without truncation, or two tools could
     * collapse onto the same registry entry. */
    if (strlen(srv->name) + strlen(name) + 5 > 80) return false;

    static const char *const WRITE[] = {
        "write", "edit", "delete", "remove", "patch", "create", "update",
        "set", "save", "modify", "insert", "put", "rename", "move", "copy"
    };
    static const char *const EXEC[] = {
        "exec", "execute", "run", "shell", "command", "spawn", "process",
        "invoke", "bash", "powershell"
    };
    static const char *const NETWORK[] = {
        "http", "https", "fetch", "download", "upload", "url", "web",
        "request", "api", "remote"
    };
    static const char *const READ[] = {
        "read", "get", "list", "find", "view", "query", "show", "inspect",
        "describe", "search", "lookup"
    };
    static const char *const BINARY[] = {
        "binary", "hex", "byte", "dump", "elf", "pe"
    };
    static const char *const FORMAT[] = {
        "format", "docx", "xlsx", "pptx", "pdf", "structure"
    };

    bool b_write = tool->write_tool ||
                   has_any(name, WRITE, sizeof WRITE / sizeof WRITE[0]) ||
                   has_any(desc, WRITE, sizeof WRITE / sizeof WRITE[0]);
    bool b_exec = has_any(name, EXEC, sizeof EXEC / sizeof EXEC[0]) ||
                  has_any(desc, EXEC, sizeof EXEC / sizeof EXEC[0]);
    bool b_net = has_any(name, NETWORK, sizeof NETWORK / sizeof NETWORK[0]) ||
                 has_any(desc, NETWORK, sizeof NETWORK / sizeof NETWORK[0]);
    bool b_read = has_any(name, READ, sizeof READ / sizeof READ[0]) ||
                  has_any(desc, READ, sizeof READ / sizeof READ[0]);
    bool b_bin = has_any(name, BINARY, sizeof BINARY / sizeof BINARY[0]) ||
                 has_any(desc, BINARY, sizeof BINARY / sizeof BINARY[0]);
    bool b_fmt = has_any(name, FORMAT, sizeof FORMAT / sizeof FORMAT[0]) ||
                 has_any(desc, FORMAT, sizeof FORMAT / sizeof FORMAT[0]);

    np_tool_desc_t d;
    memset(&d, 0, sizeof d);
    snprintf(d.id, sizeof d.id, "mcp:%s:%s", srv->name, name);
    d.kind = NP_TOOL_MCP;
    cpy(d.name, sizeof d.name, name);
    cpy(d.description, sizeof d.description, desc);
    cpy(d.source, sizeof d.source, srv->endpoint[0] ? srv->endpoint : srv->name);
    cpy(d.sha256, sizeof d.sha256, srv->sha256);
    cpy(d.version, sizeof d.version, "1");
    d.health = srv->health;
    d.fail_streak = srv->fail_streak;
    d.core = false;
    d.budget = 3;

    /* Fail-closed risk ladder. An unrecognised tool is EXEC, never READONLY. */
    if (b_write) d.risk = NP_RISK_WRITE;
    else if (b_exec) d.risk = NP_RISK_EXEC;
    else if (b_net) d.risk = NP_RISK_NETWORK;
    else if (b_read) d.risk = NP_RISK_READONLY;
    else d.risk = NP_RISK_EXEC;

    unsigned scopes = NP_SCOPE_NONE;
    if (b_read) scopes |= NP_SCOPE_TEXT | NP_SCOPE_FS_READ;
    if (b_bin) scopes |= NP_SCOPE_BINARY;
    if (b_fmt) scopes |= NP_SCOPE_FORMAT;
    if (b_net) scopes |= NP_SCOPE_NETWORK;
    if (b_exec) scopes |= NP_SCOPE_EXEC;
    if (b_write) scopes |= NP_SCOPE_FS_WRITE;
    d.scopes = scopes;

    /* Only a narrow, derived, healthy read/network tool is pre-authorized.
     * Write and exec tools need an explicit user grant, and a server without
     * allow_write can never expose a write tool to the routing plane. */
    d.authorized = srv->enabled && srv->health && scopes != NP_SCOPE_NONE &&
                   d.risk != NP_RISK_WRITE && d.risk != NP_RISK_EXEC;

    *out_desc = d;
    return true;
}

bool np_mcp_runtime_tool_id(const np_mcp_server_t *srv,
                            const np_mcp_tool_t *tool,
                            char *out, size_t cap) {
    if (!srv || !tool || !out || cap == 0) return false;
    if (!valid_id_part(srv->name, sizeof srv->name) ||
        !valid_id_part(tool->name, sizeof tool->name)) return false;
    int n = snprintf(out, cap, "mcp:%s:%s", srv->name, tool->name);
    return n > 0 && (size_t)n < cap;
}

np_mcp_runtime_t *np_mcp_runtime_create(np_mcp_store_t *store,
                                        np_registry_t *reg,
                                        np_agent_loop_t *loop) {
    if (!store || !reg || !loop) return NULL;
    np_mcp_runtime_t *rt = (np_mcp_runtime_t *)calloc(1, sizeof *rt);
    if (!rt) return NULL;
    rt->ctxs = (np_mcp_exec_ctx_t *)calloc(NP_MCP_RT_MAX_BINDINGS,
                                          sizeof *rt->ctxs);
    if (!rt->ctxs) { free(rt); return NULL; }
    rt->store = store;
    rt->reg = reg;
    rt->loop = loop;
    return rt;
}

void np_mcp_runtime_destroy(np_mcp_runtime_t *rt) {
    if (!rt) return;
    free(rt->ctxs);
    free(rt);
}

void np_mcp_runtime_set_transport(np_mcp_runtime_t *rt,
                                  np_mcp_transport_fn transport,
                                  np_mcp_secret_fn resolve,
                                  void *user) {
    if (!rt) return;
    rt->transport = transport;
    rt->resolve = resolve;
    rt->user = user;
}

static np_mcp_exec_ctx_t *find_ctx(np_mcp_runtime_t *rt,
                                   const char *server, const char *tool) {
    if (!rt || !server || !tool) return NULL;
    for (size_t i = 0; i < rt->nctx; ++i)
        if (strcmp(rt->ctxs[i].server, server) == 0 &&
            strcmp(rt->ctxs[i].tool, tool) == 0)
            return &rt->ctxs[i];
    return NULL;
}

size_t np_mcp_runtime_sync(np_mcp_runtime_t *rt) {
    if (!rt) return 0;
    /* Every previously published binding is presumptively stale. Withdraw it
     * from BOTH planes: leaving a registry entry behind would keep routing a
     * tool whose executor is no longer active (disable / health failure). */
    for (size_t i = 0; i < rt->nctx; ++i) {
        if (rt->ctxs[i].active && rt->ctxs[i].id[0])
            np_registry_remove(rt->reg, rt->ctxs[i].id);
        rt->ctxs[i].active = false;
    }

    size_t registered = 0;
    for (size_t si = 0; si < np_mcp_count(rt->store); ++si) {
        const np_mcp_server_t *srv = np_mcp_at(rt->store, si);
        if (!srv || !srv->enabled || !srv->health) continue;
        for (size_t ti = 0; ti < np_mcp_tool_count(rt->store, srv->name); ++ti) {
            const np_mcp_tool_t *tool = np_mcp_tool_at(rt->store, srv->name, ti);
            if (!tool || !tool->enabled) continue;
            np_tool_desc_t d;
            if (!np_mcp_runtime_derive(srv, tool, &d)) continue;
            /* Registration failure is never retried with a safer descriptor. */
            if (!np_registry_register(rt->reg, &d)) continue;

            np_mcp_exec_ctx_t *ctx = find_ctx(rt, srv->name, tool->name);
            if (!ctx) {
                if (rt->nctx >= NP_MCP_RT_MAX_BINDINGS) {
                    np_registry_remove(rt->reg, d.id);
                    continue;
                }
                ctx = &rt->ctxs[rt->nctx++];
                memset(ctx, 0, sizeof *ctx);
                ctx->rt = rt;
                cpy(ctx->id, sizeof ctx->id, d.id);
                cpy(ctx->server, sizeof ctx->server, srv->name);
                cpy(ctx->tool, sizeof ctx->tool, tool->name);
            }
            if (!np_agent_loop_bind(rt->loop, d.id, np_mcp_runtime_exec, ctx)) {
                np_registry_remove(rt->reg, d.id);
                continue;
            }
            ctx->active = true;
            ++registered;
        }
    }
    return registered;
}

size_t np_mcp_runtime_discover_all(np_mcp_runtime_t *rt) {
    if (!rt || !rt->transport) return 0;
    for (size_t i = 0; i < np_mcp_count(rt->store); ++i) {
        const np_mcp_server_t *srv = np_mcp_at(rt->store, i);
        if (!srv || !srv->enabled) continue;
        np_mcp_status_t st = NP_MCP_OK;
        np_mcp_discover(rt->store, srv->name, rt->transport,
                        rt->resolve, rt->user, &st);
        /* np_mcp_call requires a passing health check; do it at startup too. */
        np_mcp_health_check(rt->store, srv->name, rt->transport,
                            rt->resolve, rt->user);
    }
    return np_mcp_runtime_sync(rt);
}

size_t np_mcp_runtime_health_all(np_mcp_runtime_t *rt) {
    if (!rt || !rt->transport) return 0;
    size_t healthy = 0;
    for (size_t i = 0; i < np_mcp_count(rt->store); ++i) {
        const np_mcp_server_t *srv = np_mcp_at(rt->store, i);
        if (!srv || !srv->enabled) continue;
        if (np_mcp_health_check(rt->store, srv->name, rt->transport,
                                rt->resolve, rt->user))
            ++healthy;
    }
    np_mcp_runtime_sync(rt);
    return healthy;
}

static np_mcp_exec_ctx_t *find_ctx_by_id(np_mcp_runtime_t *rt,
                                         const char *tool_id) {
    if (!rt || !tool_id) return NULL;
    for (size_t i = 0; i < rt->nctx; ++i)
        if (strcmp(rt->ctxs[i].id, tool_id) == 0) return &rt->ctxs[i];
    return NULL;
}

bool np_mcp_runtime_set_authorized(np_mcp_runtime_t *rt,
                                   const char *tool_id, bool allowed) {
    if (!rt || !tool_id) return false;
    const np_tool_desc_t *d = np_registry_get(rt->reg, tool_id);
    if (!d) return false;
    np_mcp_exec_ctx_t *ctx = find_ctx_by_id(rt, tool_id);
    if (!ctx) return false;
    const np_mcp_server_t *srv = np_mcp_get(rt->store, ctx->server);
    if (!srv) return false;
    /* Explicit user grant cannot override the server-level write ban. */
    if (allowed && d->risk == NP_RISK_WRITE && !srv->allow_write) return false;
    return np_registry_set_authorized(rt->reg, tool_id, allowed);
}

bool np_mcp_runtime_invoke(np_mcp_runtime_t *rt, const char *tool_id,
                           const char *args_json,
                           char *out, size_t out_cap,
                           char *err, size_t err_cap) {
    if (err && err_cap) err[0] = 0;
    if (!rt || !tool_id) return false;
    /* Registry gate: withdrawn, unauthorized or failed tools are refused
     * before any transport call is attempted. */
    const np_tool_desc_t *d = np_registry_get(rt->reg, tool_id);
    if (!d || !np_tool_eligible(d, 1 << 20)) {
        if (err && err_cap)
            snprintf(err, err_cap, "tool is not eligible in registry");
        return false;
    }
    const char *s1 = strchr(tool_id, ':');
    if (!s1) return false;
    const char *s2 = strchr(s1 + 1, ':');
    if (!s2 || s2 == s1 + 1 || !s2[1]) return false;
    size_t slen = (size_t)(s2 - (s1 + 1));
    if (slen >= 64 || strlen(s2 + 1) >= 80) return false;
    char server[64], tool[80];
    memcpy(server, s1 + 1, slen);
    server[slen] = 0;
    cpy(tool, sizeof tool, s2 + 1);
    np_mcp_exec_ctx_t *ctx = find_ctx(rt, server, tool);
    if (!ctx) return false;
    return np_mcp_runtime_exec(args_json, out, out_cap, err, err_cap, ctx);
}

bool np_mcp_runtime_exec(const char *args_json,
                         char *out, size_t out_cap,
                         char *err, size_t err_cap,
                         void *user) {
    if (err && err_cap) err[0] = 0;
    np_mcp_exec_ctx_t *ctx = (np_mcp_exec_ctx_t *)user;
    if (!ctx || !ctx->active || !ctx->rt) {
        if (err && err_cap)
            snprintf(err, err_cap, "MCP tool binding is no longer active");
        return false;
    }
    np_mcp_runtime_t *rt = ctx->rt;
    /* The agent loop calls this executor directly, so re-check the registry
     * gate here: authorization may have been withdrawn after discovery. */
    const np_tool_desc_t *d = np_registry_get(rt->reg, ctx->id);
    if (!d || !np_tool_eligible(d, 1 << 20)) {
        if (err && err_cap)
            snprintf(err, err_cap, "tool is not eligible in registry");
        return false;
    }
    const np_mcp_server_t *srv = np_mcp_get(rt->store, ctx->server);
    if (!srv || (d->risk == NP_RISK_WRITE && !srv->allow_write)) {
        if (err && err_cap)
            snprintf(err, err_cap, "write tool denied by server policy");
        return false;
    }
    char raw[NP_MCP_OUT_CAP];
    raw[0] = 0;
    np_mcp_status_t st = np_mcp_call(rt->store, ctx->server, ctx->tool,
                                     args_json, rt->transport, rt->resolve,
                                     rt->user, raw, sizeof raw);
    if (st != NP_MCP_OK) {
        if (err && err_cap)
            snprintf(err, err_cap, "MCP call failed: %s", np_mcp_status_name(st));
        return false;
    }
    /* Untrusted tool output: sanitize once more at the context boundary so
     * the guarantee does not depend on a single call site inside np_mcp. */
    np_mcp_sanitize(raw, out, out_cap);
    return true;
}
