/* np_skill_runtime.c - installed Skills as routable, bounded context tools. */
#include "np_skill_runtime.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NP_SKILL_RT_MAX      NP_SKILL_MAX
#define NP_SKILL_RT_TEXT_CAP (64u * 1024u)

typedef struct {
    np_skill_runtime_t *rt;
    char                id[80];
    char                name[64];
    char                version[24];
    bool                active;
} np_skill_exec_ctx_t;

struct np_skill_runtime {
    np_skill_store_t *store;
    np_registry_t    *reg;
    np_agent_loop_t  *loop;
    np_skill_exec_ctx_t ctxs[NP_SKILL_RT_MAX];
    size_t              nctx;
};

static void cpy(char *d, size_t cap, const char *s) {
    if (!d || cap == 0) return;
    size_t i = 0;
    if (s) for (; i + 1 < cap && s[i]; ++i) d[i] = s[i];
    d[i] = 0;
}

static bool valid_name(const char *s, size_t cap) {
    if (!s || !*s || strlen(s) >= cap) return false;
    for (const char *p = s; *p; ++p) {
        unsigned char c = (unsigned char)*p;
        if (!(c == '_' || c == '-' || c == '.' ||
              (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9'))) return false;
    }
    return true;
}

/* Skill instructions are untrusted marketplace content: strip control
 * characters other than whitespace and keep a hard cap. */
static bool read_skill_text(const np_skill_runtime_t *rt,
                            const np_skill_t *skill,
                            char *out, size_t out_cap) {
    if (!rt || !skill || !out || out_cap < 2) return false;
    out[0] = 0;
    const char *root = np_skill_store_root(rt->store);
    if (!root || !*root || !valid_name(skill->name, sizeof skill->name) ||
        !valid_name(skill->version, sizeof skill->version)) return false;

    char path[640];
#ifdef _WIN32
    snprintf(path, sizeof path, "%s\\%s-%s\\SKILL.md",
             root, skill->name, skill->version);
#else
    snprintf(path, sizeof path, "%s/%s-%s/SKILL.md",
             root, skill->name, skill->version);
#endif
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    char raw[NP_SKILL_RT_TEXT_CAP];
    size_t n = fread(raw, 1, sizeof raw - 1, f);
    bool too_big = !feof(f);
    fclose(f);
    raw[n] = 0;

    size_t o = 0;
    for (size_t i = 0; i < n && o + 1 < out_cap; ++i) {
        unsigned char c = (unsigned char)raw[i];
        if (c < 0x20 && c != '\n' && c != '\r' && c != '\t') continue;
        out[o++] = raw[i];
    }
    out[o] = 0;
    if (too_big && o + 10 < out_cap) memcpy(out + o, "\n...[cut]", 10);
    return o > 0;
}

np_skill_runtime_t *np_skill_runtime_create(np_skill_store_t *store,
                                            np_registry_t *reg,
                                            np_agent_loop_t *loop) {
    if (!store || !reg || !loop) return NULL;
    np_skill_runtime_t *rt = (np_skill_runtime_t *)calloc(1, sizeof *rt);
    if (!rt) return NULL;
    rt->store = store;
    rt->reg = reg;
    rt->loop = loop;
    return rt;
}

void np_skill_runtime_destroy(np_skill_runtime_t *rt) { free(rt); }

static np_skill_exec_ctx_t *find_ctx(np_skill_runtime_t *rt, const char *name) {
    if (!rt || !name) return NULL;
    for (size_t i = 0; i < rt->nctx; ++i)
        if (strcmp(rt->ctxs[i].name, name) == 0) return &rt->ctxs[i];
    return NULL;
}

size_t np_skill_runtime_sync(np_skill_runtime_t *rt) {
    if (!rt) return 0;
    for (size_t i = 0; i < rt->nctx; ++i) {
        if (rt->ctxs[i].active && rt->ctxs[i].id[0])
            np_registry_remove(rt->reg, rt->ctxs[i].id);
        rt->ctxs[i].active = false;
    }

    size_t registered = 0;
    np_skill_t skills[NP_SKILL_MAX];
    size_t nskills = np_skill_list(rt->store, skills, NP_SKILL_MAX);
    for (size_t i = 0; i < nskills; ++i) {
        const np_skill_t *s = &skills[i];
        if (!s->enabled || !valid_name(s->name, sizeof s->name)) continue;

        np_tool_desc_t d;
        memset(&d, 0, sizeof d);
        snprintf(d.id, sizeof d.id, "skill:%s", s->name);
        if (strlen(s->name) + 7 >= sizeof d.id) continue;
        d.kind = NP_TOOL_SKILL;
        cpy(d.name, sizeof d.name, s->name);
        cpy(d.description, sizeof d.description, s->description);
        cpy(d.source, sizeof d.source, s->source_url[0] ? s->source_url : "local");
        cpy(d.sha256, sizeof d.sha256, s->sha256);
        cpy(d.version, sizeof d.version, s->version);
        /* Skills are treated as executable capability even though this
         * runtime only loads instructions: fail-closed classification. */
        d.risk = NP_RISK_EXEC;
        d.scopes = NP_SCOPE_TEXT;
        d.budget = 2;
        d.core = false;
        char probe[64];
        d.health = read_skill_text(rt, s, probe, sizeof probe);
        d.authorized = d.health && s->sha256[0] != 0;
        d.fail_streak = 0;

        if (!np_registry_register(rt->reg, &d)) continue;
        np_skill_exec_ctx_t *ctx = find_ctx(rt, s->name);
        if (!ctx) {
            if (rt->nctx >= NP_SKILL_RT_MAX) {
                np_registry_remove(rt->reg, d.id);
                continue;
            }
            ctx = &rt->ctxs[rt->nctx++];
            memset(ctx, 0, sizeof *ctx);
            ctx->rt = rt;
            cpy(ctx->id, sizeof ctx->id, d.id);
            cpy(ctx->name, sizeof ctx->name, s->name);
            cpy(ctx->version, sizeof ctx->version, s->version);
        } else {
            cpy(ctx->version, sizeof ctx->version, s->version);
        }
        if (!np_agent_loop_bind(rt->loop, d.id, np_skill_runtime_exec, ctx)) {
            np_registry_remove(rt->reg, d.id);
            continue;
        }
        ctx->active = true;
        ++registered;
    }
    return registered;
}

bool np_skill_runtime_exec(const char *args_json,
                           char *out, size_t out_cap,
                           char *err, size_t err_cap,
                           void *user) {
    (void)args_json;   /* a skill is an instruction bundle, not a function */
    if (err && err_cap) err[0] = 0;
    np_skill_exec_ctx_t *ctx = (np_skill_exec_ctx_t *)user;
    if (!ctx || !ctx->active || !ctx->rt) {
        if (err && err_cap) snprintf(err, err_cap, "skill binding is no longer active");
        return false;
    }
    if (out && out_cap) out[0] = 0;
    const np_skill_t *s = np_skill_find(ctx->rt->store, ctx->name);
    if (!s || !s->enabled) {
        if (err && err_cap) snprintf(err, err_cap, "skill is not installed or enabled");
        return false;
    }
    if (!read_skill_text(ctx->rt, s, out, out_cap)) {
        if (err && err_cap) snprintf(err, err_cap, "SKILL.md is missing or unreadable");
        return false;
    }
    return true;
}

bool np_skill_runtime_invoke(np_skill_runtime_t *rt, const char *tool_id,
                             char *out, size_t out_cap,
                             char *err, size_t err_cap) {
    if (err && err_cap) err[0] = 0;
    if (!rt || !tool_id || strncmp(tool_id, "skill:", 6) != 0) return false;
    const np_tool_desc_t *d = np_registry_get(rt->reg, tool_id);
    if (!d || !np_tool_eligible(d, 1 << 20)) {
        if (err && err_cap) snprintf(err, err_cap, "skill is not eligible in registry");
        return false;
    }
    np_skill_exec_ctx_t *ctx = find_ctx(rt, tool_id + 6);
    if (!ctx) return false;
    return np_skill_runtime_exec(NULL, out, out_cap, err, err_cap, ctx);
}
