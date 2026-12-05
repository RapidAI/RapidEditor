#ifndef NP_SKILL_RUNTIME_H
#define NP_SKILL_RUNTIME_H

/*
 * np_skill_runtime.h - make installed Skills callable tools.
 *
 * A Skill in RapidEditor is an instruction bundle (SKILL.md), not a script
 * runner. "Executing" a skill means loading its manifest/instructions into
 * the model context with bounded, sanitized text. No entry command is spawned:
 * that would turn an installed marketplace package into arbitrary code
 * execution inside the editor process.
 */
#ifdef __cplusplus
extern "C" {
#endif

#include "np_skillmgr.h"
#include "np_capability.h"
#include "np_agent_loop.h"

typedef struct np_skill_runtime np_skill_runtime_t;

np_skill_runtime_t *np_skill_runtime_create(np_skill_store_t *store,
                                            np_registry_t *reg,
                                            np_agent_loop_t *loop);
void np_skill_runtime_destroy(np_skill_runtime_t *rt);

/* Republish installed+enabled skills into registry and executor bindings.
 * Returns the number of skills now registered. */
size_t np_skill_runtime_sync(np_skill_runtime_t *rt);

/* Load a skill's instructions by qualified id (skill:<name>). */
bool np_skill_runtime_invoke(np_skill_runtime_t *rt, const char *tool_id,
                             char *out, size_t out_cap,
                             char *err, size_t err_cap);

/* Agent-loop executor. `user` is a runtime-owned binding. */
bool np_skill_runtime_exec(const char *args_json,
                           char *out, size_t out_cap,
                           char *err, size_t err_cap,
                           void *user);

#ifdef __cplusplus
}
#endif
#endif /* NP_SKILL_RUNTIME_H */
