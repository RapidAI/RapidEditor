#ifndef NP_JSON_H
#define NP_JSON_H

/*
 * np_json.h - bounded read-only JSON parser.
 *
 * Why this exists: the OpenAI client used strstr(json, "\"key\"") to pull
 * fields out of a response. That picks the FIRST match anywhere in the
 * document, which is wrong for tool_calls (arrays of objects with nested
 * `name` keys and stringified JSON in `arguments`) and even for an ordinary
 * `content` that happens to contain the text "content".
 *
 * This is a minimal DOM, not a general-purpose JSON library. It is pure C99,
 * has no dependencies, and is deliberately bounded: malformed or hostile
 * input fails closed instead of recursing forever or exhausting memory.
 *
 * All strings returned by np_json_str() are owned by the tree and valid
 * until np_json_free(). The caller must not free or modify them.
 */
#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stddef.h>

typedef enum {
    NP_JSON_NULL = 0,
    NP_JSON_BOOL,
    NP_JSON_NUMBER,
    NP_JSON_STRING,
    NP_JSON_ARRAY,
    NP_JSON_OBJECT
} np_json_type_t;

typedef struct np_json np_json_t;

/* Parse `len` bytes. `text` need not be NUL-terminated.
 * Returns NULL on any error and writes a short diagnostic to `err` if given.
 * Trailing bytes after the first complete value are rejected. */
np_json_t *np_json_parse(const char *text, size_t len,
                         char *err, size_t err_cap);

/* Free a tree. Safe with NULL. */
void np_json_free(np_json_t *v);

np_json_type_t np_json_type(const np_json_t *v);

/* Object member lookup. Exact key match, case sensitive. Returns NULL if
 * `v` is not an object or the key is absent. */
const np_json_t *np_json_get(const np_json_t *v, const char *key);

/* Array / object element count. Returns 0 for non-arrays and non-objects. */
size_t np_json_len(const np_json_t *v);

/* Array element by index. Returns NULL when out of range or not an array. */
const np_json_t *np_json_at(const np_json_t *v, size_t i);

/* Object value by index. Returns NULL when out of range or not an object. */
const np_json_t *np_json_value_at(const np_json_t *v, size_t i);

/* Object key by index. Returns NULL when out of range or not an object. */
const char *np_json_key_at(const np_json_t *v, size_t i);

/* Decoded UTF-8 string, or NULL when the node is not a string. */
const char *np_json_str(const np_json_t *v);

/* Length of the decoded string in bytes (excluding the NUL terminator). */
size_t np_json_str_len(const np_json_t *v);

/* Scalar conversions. False when the node is not of the matching type.
 * Booleans and numbers are also exposed as text via np_json_str(). */
bool np_json_bool(const np_json_t *v, bool *out);

/* Escape a raw UTF-8 string into a JSON string literal (without the surrounding
 * quotes). Bounded; control characters below 0x20 become a single space. */
void np_json_escape(const char *s, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
#endif /* NP_JSON_H */
