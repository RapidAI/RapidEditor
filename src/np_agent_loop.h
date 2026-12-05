#ifndef NP_AGENT_LOOP_H
#define NP_AGENT_LOOP_H

/*
 * np_agent_loop.h - model -> tool_calls -> local execution -> result loop.
 *
 * Routing (np_capability) and execution (this module) are deliberately
 * separate: np_capability promises "pure C99, no network or LLM", and its
 * np_tool_desc_t has no user-data slot. The agent loop owns the id -> function
 * dispatch table and borrows tool ids from np_registry_route.
 *
 * Fail-closed rules:
 *   - an unbound tool id is an error, never silently skipped
 *   - bounded rounds, bounded tool results, no unbounded growth
 *   - execution failure is reported to the caller, not swallowed
 */
#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stddef.h>

#include "np_openai.h"

#define NP_AGENT_MAX_TURNS 8

typedef bool (*np_tool_exec_fn)(const char *args_json,
                                char *out, size_t out_cap,
                                char *err, size_t err_cap,
                                void *user);

typedef struct np_agent_loop np_agent_loop_t;

np_agent_loop_t *np_agent_loop_create(void);
void np_agent_loop_destroy(np_agent_loop_t *l);

/* Bind a tool id to a local executor. Ids should match registry ids, e.g.
 * "editor.text.read" or "mcp:<server>:<tool>". Duplicates replace. */
bool np_agent_loop_bind(np_agent_loop_t *l, const char *tool_id,
                        np_tool_exec_fn fn, void *user);

size_t np_agent_loop_bound_count(const np_agent_loop_t *l);

/* Run one conversation. Plain-text answers finish in one turn; tool calls
 * are executed and their results fed back as role:"tool" messages until the
 * model stops calling tools or max_turns (capped at NP_AGENT_MAX_TURNS) is
 * reached. Returns false on transport, parse, dispatch or execution error. */
bool np_agent_loop_run(np_agent_loop_t *l,
                       const char *base_url, const char *api_key,
                       const char *model, const char *prompt,
                       const np_llm_tool_t *tools, size_t ntools,
                       size_t max_turns,
                       char *out_text, size_t out_cap,
                       char *err, size_t err_cap);

#ifdef __cplusplus
}
#endif
#endif /* NP_AGENT_LOOP_H */
