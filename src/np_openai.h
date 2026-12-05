#ifndef NP_OPENAI_H
#define NP_OPENAI_H

/* Minimal OpenAI-compatible client for user-configured LLM providers
 * (OpenAI / DeepSeek / Qwen / Moonshot / self-hosted vLLM ...). Anything
 * that serves /v1/chat/completions and /v1/models works.
 *
 * All calls are synchronous and intended to run on a worker thread. */

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NP_LLM_PROV_NAME_CAP 64
#define NP_LLM_PROV_URL_CAP 256
#define NP_LLM_PROV_KEY_CAP 256
#define NP_LLM_PROV_MODEL_CAP 128
#define NP_LLM_PROV_MODELS_CAP 4096

typedef struct {
    char name[NP_LLM_PROV_NAME_CAP];    /* display name, e.g. "DeepSeek" */
    char url[NP_LLM_PROV_URL_CAP];      /* base URL, e.g. https://api.deepseek.com */
    char api_key[NP_LLM_PROV_KEY_CAP];
    char model[NP_LLM_PROV_MODEL_CAP];  /* selected model id */
    char models[NP_LLM_PROV_MODELS_CAP];/* cached model ids, comma-separated */
    float temperature;                  /* 0 = provider default (omitted) */
    int   max_tokens;                   /* 0 = provider default (omitted) */
} np_llm_provider;

/* ---- Tool calling (OpenAI-compatible /v1/chat/completions) ------------ */

#define NP_LLM_TOOL_NAME_CAP     64
#define NP_LLM_TOOL_DESC_CAP     256
#define NP_LLM_TOOL_SCHEMA_CAP   2048
#define NP_LLM_TOOL_CALL_ID_CAP  80
#define NP_LLM_TOOL_ARGS_CAP     4096
#define NP_LLM_MSG_CONTENT_CAP   16384
#define NP_LLM_MSG_MAX_CALLS     16

/* Function descriptor sent in the request's `tools` array.
 * parameters_json is already a JSON Schema object and is embedded verbatim. */
typedef struct {
    char name[NP_LLM_TOOL_NAME_CAP];
    char description[NP_LLM_TOOL_DESC_CAP];
    char parameters_json[NP_LLM_TOOL_SCHEMA_CAP];
} np_llm_tool_t;

/* One model-issued tool call parsed from choices[0].message.tool_calls. */
typedef struct {
    char id[NP_LLM_TOOL_CALL_ID_CAP];
    char name[NP_LLM_TOOL_NAME_CAP];
    char arguments[NP_LLM_TOOL_ARGS_CAP];   /* unescaped JSON text */
} np_llm_tool_call_t;

/* One conversation message. role is "user", "assistant" or "tool".
 * Assistant messages may carry tool_calls; tool messages must carry the
 * matching tool_call_id so the provider can pair the result. */
typedef struct {
    char role[16];
    char content[NP_LLM_MSG_CONTENT_CAP];
    char tool_call_id[NP_LLM_TOOL_CALL_ID_CAP];
    np_llm_tool_call_t calls[NP_LLM_MSG_MAX_CALLS];
    size_t ncalls;
} np_llm_message_t;

/* Single-turn convenience: sends one user message with `tools` attached.
 * On entry *out_ncalls is the capacity of out_calls; on exit it is the
 * number of parsed calls (0 when the model answered with plain text). */
bool np_openai_chat_tools(const char *base_url, const char *api_key,
                          const char *model, const char *prompt,
                          const np_llm_tool_t *tools, size_t ntools,
                          np_llm_tool_call_t *out_calls, size_t *out_ncalls,
                          char *out_text, size_t out_cap,
                          char *err, size_t err_cap);

/* Multi-turn variant used by the agent loop for role:"tool" results. */
bool np_openai_chat_tools_ex(const char *base_url, const char *api_key,
                             const char *model,
                             const np_llm_message_t *msgs, size_t nmsgs,
                             const np_llm_tool_t *tools, size_t ntools,
                             np_llm_tool_call_t *out_calls, size_t *out_ncalls,
                             char *out_text, size_t out_cap,
                             char *err, size_t err_cap);

/* Optional sampling parameters applied to the next chat / stream calls made
 * by THIS thread's workers. Zero values omit the JSON fields entirely. */
void np_openai_set_params(float temperature, int max_tokens);

/* One non-streaming chat completion. Returns true and writes
 * choices[0].message.content to `out`; errors go to `err`. */
bool np_openai_chat(const char *base_url, const char *api_key,
                    const char *model, const char *prompt,
                    char *out, size_t out_cap,
                    char *err, size_t err_cap);

/* Variant with per-call sampling params and timeout: temperature/max_tokens
 * follow the np_llm_provider convention (0 = omit the JSON field), while
 * timeout_sec overrides the default 120s. Lets lightweight callers (inline
 * completion) stay cheap and fail fast without touching the global params
 * set via np_openai_set_params. */
bool np_openai_chat_ex(const char *base_url, const char *api_key,
                       const char *model, const char *prompt,
                       float temperature, int max_tokens, int timeout_sec,
                       char *out, size_t out_cap,
                       char *err, size_t err_cap);

/* Streaming chat completion for OpenAI-compatible SSE endpoints. `out` is
 * appended to as each `content` delta arrives; `on_delta` is invoked with the
 * decoded delta (may be NULL). Returning false from `on_delta` aborts. */
typedef bool (*np_llm_delta_cb)(const char *delta, size_t len, void *user);

/* Streaming variant that also accumulates tool_calls deltas. OpenAI sends
 * `arguments` split across many SSE lines; this function concatenates them
 * by `index` before returning. Plain-text streaming still works via the
 * existing np_openai_chat_stream(). */
bool np_openai_chat_stream_tools(const char *base_url, const char *api_key,
                                 const char *model, const char *prompt,
                                 char *out, size_t out_cap,
                                 np_llm_tool_call_t *out_calls,
                                 size_t *out_ncalls,
                                 char *err, size_t err_cap,
                                 volatile bool *cancel,
                                 np_llm_delta_cb on_delta, void *user);

bool np_openai_chat_stream(const char *base_url, const char *api_key,
                           const char *model, const char *prompt,
                           char *out, size_t out_cap,
                           char *err, size_t err_cap,
                           volatile bool *cancel,
                           np_llm_delta_cb on_delta, void *user);

/* Same as np_openai_chat_stream but with an explicit absolute endpoint path
 * (must start with '/', no scheme). Used by providers whose OpenAI-compatible
 * API is mounted under a custom prefix (e.g. maclaw's /api/llm/v1/...). */
bool np_openai_chat_stream_url(const char *base_url, const char *endpoint,
                               const char *api_key, const char *model,
                               const char *prompt, char *out, size_t out_cap,
                               char *err, size_t err_cap, volatile bool *cancel,
                               np_llm_delta_cb on_delta, void *user);

/* GET /v1/models and collect the model ids into `out_csv` (comma-separated,
 * bounded by `cap`). Returns the number of models found, or -1 on error. */
int np_openai_list_models(const char *base_url, const char *api_key,
                          char *out_csv, size_t cap,
                          char *err, size_t err_cap);

/* Extract a string field from a JSON object (handles escapes). */
bool np_openai_json_get_string(const char *json, const char *key,
                               char *out, size_t cap);

#ifdef __cplusplus
}
#endif
#endif /* NP_OPENAI_H */
