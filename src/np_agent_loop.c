#include "np_agent_loop.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NP_AGENT_MAX_BINDINGS 64
#define NP_AGENT_MAX_RESULTS  16
#define NP_AGENT_RESULT_CAP   8192

typedef struct {
    char id[128];
    np_tool_exec_fn fn;
    void *user;
} np_agent_binding;

struct np_agent_loop {
    np_agent_binding binds[NP_AGENT_MAX_BINDINGS];
    size_t nbinds;
};

np_agent_loop_t *np_agent_loop_create(void) {
    return (np_agent_loop_t *)calloc(1, sizeof(np_agent_loop_t));
}

void np_agent_loop_destroy(np_agent_loop_t *l) { free(l); }

bool np_agent_loop_bind(np_agent_loop_t *l, const char *tool_id,
                        np_tool_exec_fn fn, void *user) {
    if (!l || !tool_id || !*tool_id || !fn) return false;
    for (size_t i = 0; i < l->nbinds; i++) {
        if (!strcmp(l->binds[i].id, tool_id)) {
            l->binds[i].fn = fn;
            l->binds[i].user = user;
            return true;
        }
    }
    if (l->nbinds >= NP_AGENT_MAX_BINDINGS) return false;
    snprintf(l->binds[l->nbinds].id, sizeof l->binds[0].id, "%s", tool_id);
    l->binds[l->nbinds].fn = fn;
    l->binds[l->nbinds].user = user;
    l->nbinds++;
    return true;
}

size_t np_agent_loop_bound_count(const np_agent_loop_t *l) {
    return l ? l->nbinds : 0;
}

static const np_agent_binding *find_binding(const np_agent_loop_t *l,
                                            const char *id) {
    if (!l || !id) return NULL;
    for (size_t i = 0; i < l->nbinds; i++) {
        if (!strcmp(l->binds[i].id, id)) return &l->binds[i];
    }
    return NULL;
}

bool np_agent_loop_run(np_agent_loop_t *l,
                       const char *base_url, const char *api_key,
                       const char *model, const char *prompt,
                       const np_llm_tool_t *tools, size_t ntools,
                       size_t max_turns,
                       char *out_text, size_t out_cap,
                       char *err, size_t err_cap) {
    if (err && err_cap) err[0] = 0;
    if (out_text && out_cap) out_text[0] = 0;
    if (!l || !prompt || !out_text || !out_cap) {
        if (err && err_cap) snprintf(err, err_cap, "参数缺失");
        return false;
    }
    if (max_turns == 0 || max_turns > NP_AGENT_MAX_TURNS)
        max_turns = NP_AGENT_MAX_TURNS;

    /* ~82 KB per message -> must be heap allocated, not stack. */
    const size_t nmsg_cap = NP_AGENT_MAX_TURNS * 2 + 1;
    np_llm_message_t *msgs = (np_llm_message_t *)calloc(nmsg_cap, sizeof *msgs);
    if (!msgs) {
        if (err && err_cap) snprintf(err, err_cap, "内存不足");
        return false;
    }
    snprintf(msgs[0].role, sizeof msgs[0].role, "user");
    snprintf(msgs[0].content, sizeof msgs[0].content, "%s", prompt);
    size_t nmsgs = 1;

    /* Tool results must outlive this turn's message construction. */
    char results[NP_AGENT_MAX_RESULTS][NP_AGENT_RESULT_CAP];
    memset(results, 0, sizeof results);

    for (size_t turn = 0; turn < max_turns; turn++) {
        np_llm_tool_call_t calls[NP_AGENT_MAX_RESULTS];
        size_t ncalls = NP_AGENT_MAX_RESULTS;
        char text[NP_LLM_MSG_CONTENT_CAP];
        memset(text, 0, sizeof text);

        if (!np_openai_chat_tools_ex(base_url, api_key, model,
                                     msgs, nmsgs, tools, ntools,
                                     calls, &ncalls,
                                     text, sizeof text, err, err_cap)) {
            free(msgs);
            return false;
        }
        if (ncalls == 0) {
            size_t n = strlen(text);
            if (n >= out_cap) n = out_cap - 1;
            memcpy(out_text, text, n);
            out_text[n] = 0;
            free(msgs);
            return true;
        }
        if (ncalls > NP_AGENT_MAX_RESULTS) ncalls = NP_AGENT_MAX_RESULTS;

        /* Assistant turn carrying the tool_calls, then one tool result per
         * call with the original id so the provider can pair them. */
        size_t assistant = nmsgs++;
        if (assistant >= nmsg_cap) {
            if (err && err_cap) snprintf(err, err_cap, "轮次消息超限");
            free(msgs);
            return false;
        }
        np_llm_message_t *am = &msgs[assistant];
        snprintf(am->role, sizeof am->role, "assistant");
        am->ncalls = ncalls;
        for (size_t i = 0; i < ncalls; i++) {
            am->calls[i] = calls[i];
            const np_agent_binding *bind = find_binding(l, calls[i].id);
            if (!bind) {
                /* Also try the tool name: some providers omit a stable id. */
                bind = find_binding(l, calls[i].name);
            }
            if (!bind) {
                if (err && err_cap)
                    snprintf(err, err_cap, "工具未绑定: %s", calls[i].name);
                free(msgs);
                return false;
            }
            char ex_err[512] = {0};
            if (!bind->fn(calls[i].arguments, results[i], sizeof results[i],
                          ex_err, sizeof ex_err, bind->user)) {
                if (err && err_cap)
                    snprintf(err, err_cap, "工具执行失败: %s: %s",
                             calls[i].name,
                             ex_err[0] ? ex_err : "未知错误");
                free(msgs);
                return false;
            }
        }
        for (size_t i = 0; i < ncalls; i++) {
            if (nmsgs >= nmsg_cap) {
                if (err && err_cap) snprintf(err, err_cap, "轮次消息超限");
                free(msgs);
                return false;
            }
            np_llm_message_t *tm = &msgs[nmsgs++];
            memset(tm, 0, sizeof *tm);
            snprintf(tm->role, sizeof tm->role, "tool");
            snprintf(tm->tool_call_id, sizeof tm->tool_call_id, "%s",
                     calls[i].id[0] ? calls[i].id : calls[i].name);
            snprintf(tm->content, sizeof tm->content, "%s", results[i]);
        }
    }

    if (err && err_cap)
        snprintf(err, err_cap, "工具轮次达到上限（%zu）", max_turns);
    free(msgs);
    return false;
}
