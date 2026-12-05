/* Unit tests for the bounded JSON reader (np_json). */
#include "np_json.h"
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

static int fails = 0;
static int checks = 0;
#define CHECK(c, m) do { checks++; if (!(c)) { printf("FAIL: %s\n", m); fails++; } } while (0)

static const np_json_t *parse_ok(const char *s, const char *label) {
    char err[256] = {0};
    np_json_t *v = np_json_parse(s, strlen(s), err, sizeof err);
    if (!v) {
        printf("FAIL: %s parse: %s\n", label, err);
        fails++;
        checks++;
        return NULL;
    }
    checks++;
    return v;
}

static void test_object_and_string(void) {
    const char *s = "{\"name\":\"alpha\",\"n\":42,\"ok\":true,\"nil\":null}";
    const np_json_t *v = parse_ok(s, "object");
    if (!v) return;
    CHECK(np_json_type(v) == NP_JSON_OBJECT, "top level is object");
    CHECK(np_json_len(v) == 4, "object has 4 members");

    const np_json_t *name = np_json_get(v, "name");
    CHECK(name && np_json_str(name) && !strcmp(np_json_str(name), "alpha"), "string member");
    CHECK(name && np_json_str_len(name) == 5, "string length");

    const np_json_t *n = np_json_get(v, "n");
    CHECK(n && np_json_type(n) == NP_JSON_NUMBER, "number type");
    CHECK(n && np_json_str(n) && !strcmp(np_json_str(n), "42"), "number text");

    bool b = false;
    CHECK(np_json_bool(np_json_get(v, "ok"), &b) && b, "true value");
    CHECK(np_json_type(np_json_get(v, "nil")) == NP_JSON_NULL, "null value");
    CHECK(np_json_get(v, "missing") == NULL, "missing key returns NULL");
    CHECK(np_json_get(name, "name") == NULL, "get on non-object returns NULL");
    np_json_free((np_json_t *)v);
}

/* The exact case the old strstr extractor got wrong: the decoded text
 * itself contains a quoted "content" key. */
static void test_nested_content_key(void) {
    const char *s = "{\"choices\":[{\"message\":{\"content\":\"code says \\\"content\\\": 1\"}}],"
                    "\"content\":\"real answer\"}";
    const np_json_t *v = parse_ok(s, "nested content");
    if (!v) return;
    const np_json_t *top = np_json_get(v, "content");
    CHECK(top && !strcmp(np_json_str(top), "real answer"), "top-level content, not nested one");

    const np_json_t *choices = np_json_get(v, "choices");
    CHECK(choices && np_json_type(choices) == NP_JSON_ARRAY, "choices is array");
    const np_json_t *msg = np_json_at(choices, 0);
    CHECK(msg && np_json_get(msg, "message") != NULL, "array element is object");
    CHECK(msg && !strcmp(np_json_str(np_json_get(np_json_get(msg, "message"), "content")),
                         "code says \"content\": 1"), "nested escaped content decoded");
    np_json_free((np_json_t *)v);
}

/* tool_calls: array of objects, nested same-name keys, stringified JSON. */
static void test_tool_calls(void) {
    const char *s = "{\"tool_calls\":["
        "{\"id\":\"call_1\",\"type\":\"function\",\"function\":{\"name\":\"read_file\",\"arguments\":\"{\\\"path\\\":\\\"a.c\\\"}\"}},"
        "{\"id\":\"call_2\",\"type\":\"function\",\"function\":{\"name\":\"write_file\",\"arguments\":\"{\\\"path\\\":\\\"b.c\\\",\\\"text\\\":\\\"hi\\\"}\"}}"
        "]}";
    const np_json_t *v = parse_ok(s, "tool_calls");
    if (!v) return;
    const np_json_t *calls = np_json_get(v, "tool_calls");
    CHECK(calls && np_json_len(calls) == 2, "two tool calls parsed (strstr would see one)");

    const np_json_t *c0 = np_json_at(calls, 0);
    const np_json_t *f0 = c0 ? np_json_get(c0, "function") : NULL;
    CHECK(f0 && !strcmp(np_json_str(np_json_get(f0, "name")), "read_file"), "first function name");
    CHECK(c0 && !strcmp(np_json_str(np_json_get(c0, "id")), "call_1"), "first call id");
    const char *a0 = f0 ? np_json_str(np_json_get(f0, "arguments")) : NULL;
    CHECK(a0 && !strcmp(a0, "{\"path\":\"a.c\"}"), "first arguments unescaped to JSON text");

    const np_json_t *c1 = np_json_at(calls, 1);
    const np_json_t *f1 = c1 ? np_json_get(c1, "function") : NULL;
    CHECK(f1 && !strcmp(np_json_str(np_json_get(f1, "name")), "write_file"), "second function name");
    CHECK(c1 && !strcmp(np_json_str(np_json_get(c1, "id")), "call_2"), "second call id");

    /* the stringified arguments are themselves valid JSON */
    np_json_t *inner = np_json_parse(a0, strlen(a0), NULL, 0);
    CHECK(inner && !strcmp(np_json_str(np_json_get(inner, "path")), "a.c"), "arguments parse as JSON");
    np_json_free(inner);
    np_json_free((np_json_t *)v);
}

static void test_escapes_and_unicode(void) {
    const char *s = "{\"a\":\"line1\\nline2\\tend\",\"b\":\"\\u4f60\\u597d\","
                    "\"c\":\"\\uD83D\\uDE00\",\"d\":\"slash\\\\quote\\\"\","
                    "\"e\":\"\xe4\xbd\xa0\xe5\xa5\xbd\\n\xe4\xb8\x96\xe7\x95\x8c\"}";
    const np_json_t *v = parse_ok(s, "escapes");
    if (!v) return;
    CHECK(!strcmp(np_json_str(np_json_get(v, "a")), "line1\nline2\tend"), "control escapes");
    CHECK(!strcmp(np_json_str(np_json_get(v, "b")), "\xe4\xbd\xa0\xe5\xa5\xbd"), "CJK escapes");
    CHECK(!strcmp(np_json_str(np_json_get(v, "c")), "\xf0\x9f\x98\x80"), "surrogate pair to UTF-8");
    CHECK(!strcmp(np_json_str(np_json_get(v, "d")), "slash\\quote\""), "backslash and quote");
    CHECK(!strcmp(np_json_str(np_json_get(v, "e")), "你好\n世界"),
          "raw UTF-8 bytes are copied verbatim, not re-encoded");
    np_json_free((np_json_t *)v);
}

static void test_bad_input(void) {
    const char *bad[] = {
        "{\"a\":}",                  /* missing value */
        "{\"a\":1,}",                /* trailing comma */
        "{\"a\" 1}",                 /* missing colon */
        "{\"a\":1",                  /* unclosed object */
        "[1 2]",                     /* missing comma */
        "\"unterminated",            /* unclosed string */
        "{\"a\":\"\\uZZZZ\"}",       /* bad hex escape */
        "{\"a\":\"\\uD800\"}",       /* lone high surrogate */
        "{\"a\":\"line\nbreak\"}",   /* literal control char */
        "123 trailing",              /* trailing content */
        "",                          /* empty */
        "{\"a\":01}",                /* leading zero */
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        char err[256] = {0};
        np_json_t *v = np_json_parse(bad[i], strlen(bad[i]), err, sizeof err);
        CHECK(v == NULL, "malformed input rejected");
        CHECK(err[0] != 0, "malformed input has diagnostic");
        np_json_free(v);
    }
}

static void test_depth_limit(void) {
    char deep[512];
    size_t n = 0;
    for (int i = 0; i < 40; i++) n += (size_t)snprintf(deep + n, sizeof deep - n, "[");
    for (int i = 0; i < 40; i++) n += (size_t)snprintf(deep + n, sizeof deep - n, "]");
    char err[256] = {0};
    np_json_t *v = np_json_parse(deep, n, err, sizeof err);
    CHECK(v == NULL, "depth over 32 rejected");
    CHECK(err[0] != 0, "depth error has diagnostic");
    np_json_free(v);
}

static void test_object_index_api(void) {
    const np_json_t *v = parse_ok("{\"z\":1,\"a\":2}", "object index");
    if (!v) return;
    CHECK(np_json_len(v) == 2, "two keys");
    CHECK(np_json_key_at(v, 0) && !strcmp(np_json_key_at(v, 0), "z"), "first key");
    CHECK(np_json_key_at(v, 1) && !strcmp(np_json_key_at(v, 1), "a"), "second key");
    CHECK(np_json_value_at(v, 1) && !strcmp(np_json_str(np_json_value_at(v, 1)), "2"), "second value");
    CHECK(np_json_key_at(v, 2) == NULL, "out of range key");
    CHECK(np_json_at(v, 0) == NULL, "at() on object is NULL");
    np_json_free((np_json_t *)v);
}

int main(void) {
    test_object_and_string();
    test_nested_content_key();
    test_tool_calls();
    test_escapes_and_unicode();
    test_bad_input();
    test_depth_limit();
    test_object_index_api();
    printf("test_json: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
