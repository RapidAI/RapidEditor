/* Streamed tool_calls: arguments fragmented across SSE chunks. */
#include "np_openai.h"
#include "np_net.h"
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails = 0, checks = 0;
#define CHECK(c, m) do { checks++; if (!(c)) { printf("FAIL: %s\n", m); fails++; } } while (0)

static const char *g_sse;
static size_t g_chunk = 1;              /* default: worst-case fragmentation */

bool np_net_post_json_stream(const char *url, const char *bearer, const char *body,
                             const np_net_opts *o, int *status_out,
                             bool (*chunk_cb)(const char *, size_t, void *), void *user) {
    (void)url; (void)bearer; (void)body; (void)o;
    if (status_out) *status_out = 200;
    if (!g_sse) return false;
    size_t n = strlen(g_sse);
    for (size_t i = 0; i < n; i += g_chunk) {
        size_t k = g_chunk;
        if (k > n - i) k = n - i;
        if (!chunk_cb(g_sse + i, k, user)) return false;
    }
    return true;
}

char *np_net_post_json(const char *url, const char *bearer, const char *body,
                       const np_net_opts *o, int *status_out) {
    (void)url; (void)bearer; (void)body; (void)o;
    if (status_out) *status_out = 200;
    return g_sse ? strdup(g_sse) : NULL;
}

char *np_net_get_json(const char *url, const char *bearer,
                      const np_net_opts *o, int *status_out) {
    (void)url; (void)bearer; (void)o;
    if (status_out) *status_out = 200;
    return NULL;
}

static const char *fragmented_sse(void) {
    return "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"call_1\",\"type\":\"function\",\"function\":{\"name\":\"read_file\",\"arguments\":\"{\\\"path\\\"\"}}]}}]}\n\ndata: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"function\":{\"arguments\":\":\\\"a.c\\\"}\"}}]}}]}\n\ndata: {\"choices\":[{\"delta\":{\"content\":\"done\",\"finish_reason\":\"stop\"}}]}\n\ndata: [DONE]\n\n";
}

static const char *plain_sse(void) {
    return "data: {\"choices\":[{\"delta\":{\"content\":\"hel\"}}]}\n\ndata: {\"choices\":[{\"delta\":{\"content\":\"lo\"}}]}\n\ndata: [DONE]\n\n";
}

static void test_fragmented(void) {
    g_sse = fragmented_sse();
    g_chunk = 1;
    char out[1024] = {0}, err[256] = {0};
    np_llm_tool_call_t calls[4];
    size_t ncalls = 4;

    CHECK(np_openai_chat_stream_tools("https://x.example", NULL, "m", "read a.c",
                                      out, sizeof out, calls, &ncalls,
                                      err, sizeof err, NULL, NULL, NULL),
          "streamed tool call succeeds");
    CHECK(ncalls == 1, "one call accumulated");
    if (ncalls == 1) {
        CHECK(!strcmp(calls[0].id, "call_1"), "call id retained");
        CHECK(!strcmp(calls[0].name, "read_file"), "function name retained");
        CHECK(!strcmp(calls[0].arguments, "{\"path\":\"a.c\"}"),
              "arguments concatenated byte-for-byte across chunks");
    }
    CHECK(!strcmp(out, "done"), "plain text delta still delivered");
}

static void test_plain_stream_unchanged(void) {
    g_sse = plain_sse();
    g_chunk = 3;
    char out[256] = {0}, err[256] = {0};
    CHECK(np_openai_chat_stream("https://x.example", NULL, "m", "hi",
                                out, sizeof out, err, sizeof err,
                                NULL, NULL, NULL), "plain stream works");
    CHECK(!strcmp(out, "hello"), "deltas concatenated");
}

static void test_two_calls_by_index(void) {
    g_sse = "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"c0\",\"function\":{\"name\":\"a\",\"arguments\":\"1\"}},{\"index\":1,\"id\":\"c1\",\"function\":{\"name\":\"b\",\"arguments\":\"2\"}}]}}]}\n\ndata: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"function\":{\"arguments\":\"3\"}},{\"index\":1,\"function\":{\"arguments\":\"4\"}}]}}]}\n\ndata: [DONE]\n\n";
    g_chunk = 7;
    char out[256] = {0}, err[256] = {0};
    np_llm_tool_call_t calls[4];
    size_t ncalls = 4;
    CHECK(np_openai_chat_stream_tools("https://x.example", NULL, "m", "hi",
                                      out, sizeof out, calls, &ncalls,
                                      err, sizeof err, NULL, NULL, NULL),
          "two-call stream succeeds");
    CHECK(ncalls == 2, "two slots tracked");
    if (ncalls == 2) {
        CHECK(!strcmp(calls[0].arguments, "13") && !strcmp(calls[1].arguments, "24"),
              "fragments kept in the right index bucket");
    }
}

int main(void) {
    test_fragmented();
    test_plain_stream_unchanged();
    test_two_calls_by_index();
    printf("test_stream_tools: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
