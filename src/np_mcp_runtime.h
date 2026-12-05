#ifndef NP_MCP_RUNTIME_H
#define NP_MCP_RUNTIME_H

/*
 * np_mcp_runtime.h - bridge from discovered MCP tools to the AI tool plane.
 *
 * np_mcp owns transport / discovery / health / sanitize. np_capability owns
 * routing. np_agent_loop owns execution. This module is the only place that
 * connects the three, so every security rule lives in one auditable spot:
 *
 *   - id namespace is mcp:<server>:<tool> (no cross-server collisions)
 *   - risk/scope derivation is fail-closed: unknown tools get NP_RISK_EXEC,
 *     NP_SCOPE_NONE and authorized=false
 *   - a write tool on a server with allow_write=false is never authorized
 *   - registration failure is never downgraded to a safer-looking descriptor
 *   - tool output is sanitized again before it reaches the model context
 */
#ifdef __cplusplus
extern "C" {
#endif

#include "np_mcp.h"
#include "np_capability.h"
#include "np_agent_loop.h"

typedef struct np_mcp_runtime np_mcp_runtime_t;

np_mcp_runtime_t *np_mcp_runtime_create(np_mcp_store_t *store,
                                        np_registry_t *reg,
                                        np_agent_loop_t *loop);
void np_mcp_runtime_destroy(np_mcp_runtime_t *rt);

/* Transport and secret resolver shared by discover / health / call. */
void np_mcp_runtime_set_transport(np_mcp_runtime_t *rt,
                                  np_mcp_transport_fn transport,
                                  np_mcp_secret_fn resolve,
                                  void *user);

/* Pure, testable descriptor derivation. Returns false for an invalid
 * server/tool pair (empty names, unsafe namespace characters), in which
 * case no descriptor must be registered. */
bool np_mcp_runtime_derive(const np_mcp_server_t *srv,
                           const np_mcp_tool_t *tool,
                           np_tool_desc_t *out_desc);

/* Discover + health-check every enabled server, then refresh the registry
 * and executor bindings. Returns the number of tools now registered. */
size_t np_mcp_runtime_discover_all(np_mcp_runtime_t *rt);

/* Periodic health pass; unhealthy/disabled servers' tools are withdrawn.
 * Returns the number of healthy enabled servers. */
size_t np_mcp_runtime_health_all(np_mcp_runtime_t *rt);

/* Re-read discovered tools (e.g. after set_tool_enabled / set_allow_write).
 * Returns the number of tools now registered. Stale registry entries and
 * executor bindings are withdrawn, not merely marked inactive. */
size_t np_mcp_runtime_sync(np_mcp_runtime_t *rt);

/* Qualified id for a discovered tool. Returns false when either name is
 * unsafe for the mcp:<server>:<tool> namespace. */
bool np_mcp_runtime_tool_id(const np_mcp_server_t *srv,
                            const np_mcp_tool_t *tool,
                            char *out, size_t cap);

/* Explicit authorization gate. Refuses to authorize a write tool while the
 * server has allow_write=false; other tools follow the user's choice. */
bool np_mcp_runtime_set_authorized(np_mcp_runtime_t *rt,
                                   const char *tool_id, bool allowed);

/* Invoke a registered tool by its qualified id. Used by tests and by callers
 * that already know the id (e.g. a UI "run tool now" action). Returns false
 * for unknown / withdrawn / unauthorized tools. */
bool np_mcp_runtime_invoke(np_mcp_runtime_t *rt, const char *tool_id,
                           const char *args_json,
                           char *out, size_t out_cap,
                           char *err, size_t err_cap);

/* Agent-loop executor for an MCP tool. `user` is a per-tool binding owned by
 * the runtime. Never call directly with an untrusted pointer. */
bool np_mcp_runtime_exec(const char *args_json,
                         char *out, size_t out_cap,
                         char *err, size_t err_cap,
                         void *user);

#ifdef __cplusplus
}
#endif
#endif /* NP_MCP_RUNTIME_H */
