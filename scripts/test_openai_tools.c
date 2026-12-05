/* Unit tests for OpenAI-compatible tool calling (stub transport). */
#include "np_openai.h"
#include "np_net.h"
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails = 0, checks = 0;
#define CHECK(c, m) do { checks++; if (!(c)) { printf("FAIL: %s\n", m); fails++; } } while (0)

static char g_body[65536];
static const char *g_response;
static int g_status = 200;
static int g_calls;

char *np_net_post_json(const char *url, const char *bearer, const char *body,
                       const np_net_opts *o, int *status_out) {
    (void)url; (void)bearer; (void)o;
    snprintf(g_body, sizeof g_body, "%s", body ? body : "");
    if (status_out) *status_out = g_status;
    g_calls++;
    if (!g_response) return NULL;
    return strdup(g_response);
}


char *np_net_get_json(const char *url, const char *bearer,
                      const np_net_opts *o, int *status_out) {
    (void)url; (void)bearer; (void)o;
    if (status_out) *status_out = g_status;
    return g_response ? strdup(g_response) : NULL;
}

bool np_net_post_json_stream(const char *url, const char *bearer, const char *body,
                             const np_net_opts *o, int *status_out,
                             bool (*chunk_cb)(const char *, size_t, void *), void *user) {
    (void)url; (void)bearer; (void)body; (void)o;
    if (status_out) *status_out = g_status;
    return g_response && chunk_cb(g_response, strlen(g_response), user);
}

static np_llm_tool_t make_tool(const char *name, const char *schema) {
    np_llm_tool_t t;
    memset(&t, 0, sizeof t);
    snprintf(t.name, sizeof t.name, "%s", name);
    snprintf(t.description, sizeof t.description, "test tool");
    snprintf(t.parameters_json, sizeof t.parameters_json, "%s", schema);
    return t;
}

static const char *TWO_CALLS =
    "{\"choices\":[{\"message\":{\"role\":\"assistant\",\"content\":null,"
    "\"tool_calls\":["
    "{\"id\":\"call_1\",\"type\":\"function\",\"function\":{\"name\":\"read_file\","
    "\"arguments\":\"{\\\"path\\\":\\\"a.c\\\"}\"}},"
    "{\"id\":\"call_2\",\"type\":\"function\",\"function\":{\"name\":\"write_file\","
    "\"arguments\":\"{\\\"path\\\":\\\"b.c\\\",\\\"text\\\":\\\"hi\\\"}\"}}"
    "]}}],\"usage\":{}}";

static void test_request_and_parse(void) {
    np_llm_tool_t tools[2];
    tools[0] = make_tool("read_file", "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}}}");
    tools[1] = make_tool("write_file", "{\"type\":\"object\"}");

    g_response = TWO_CALLS;
    g_body[0] = 0;
    np_llm_tool_call_t calls[4];
    size_t ncalls = 4;
    char text[1024] = {0}, err[256] = {0};

    CHECK(np_openai_chat_tools("api.example.com", "sk-1", "m", "read a.c",
                               tools, 2, calls, &ncalls, text, sizeof text,
                               err, sizeof err), "chat_tools succeeds");
    CHECK(ncalls == 2, "two tool calls parsed");
    if (ncalls == 2) {
        CHECK(!strcmp(calls[0].id, "call_1"), "first call id");
        CHECK(!strcmp(calls[0].name, "read_file"), "first call name");
        CHECK(!strcmp(calls[0].arguments, "{\"path\":\"a.c\"}"), "first arguments unescaped");
        CHECK(!strcmp(calls[1].id, "call_2"), "second call id");
        CHECK(!strcmp(calls[1].name, "write_file"), "second call name");
    }

    /* Discriminating check: the request must carry the tools array.
     * Remove `tools` from tools_build_body and this assertion fails. */
    CHECK(strstr(g_body, "\"tools\":[") != NULL, "request carries tools array");
    CHECK(strstr(g_body, "\"type\":\"function\",\"function\":{\"name\":\"read_file\"") != NULL,
          "request carries tool descriptor");
    CHECK(strstr(g_body, "\"parameters\":{\"type\":\"object\"") != NULL,
          "JSON Schema embedded verbatim");
    CHECK(strstr(g_body, "\"messages\":[{\"role\":\"user\"") != NULL,
          "request carries user message");
}

static void test_plain_answer(void) {
    np_llm_tool_t tool = make_tool("read_file", "{}");
    g_response = "{\"choices\":[{\"message\":{\"role\":\"assistant\",\"content\":\"done\"}}]}";
    np_llm_tool_call_t calls[2];
    size_t ncalls = 2;
    char text[256] = {0}, err[256] = {0};
    CHECK(np_openai_chat_tools("https://x.example", NULL, "m", "hi",
                               &tool, 1, calls, &ncalls, text, sizeof text,
                               err, sizeof err), "plain answer succeeds");
    CHECK(ncalls == 0, "no tool calls");
    CHECK(!strcmp(text, "done"), "text returned");
}

static void test_multiturn_tool_result(void) {
    np_llm_message_t msgs[3];
    memset(msgs, 0, sizeof msgs);
    snprintf(msgs[0].role, sizeof msgs[0].role, "user");
    snprintf(msgs[0].content, sizeof msgs[0].content, "read a.c");
    snprintf(msgs[1].role, sizeof msgs[1].role, "assistant");
    msgs[1].ncalls = 1;
    snprintf(msgs[1].calls[0].id, sizeof msgs[1].calls[0].id, "call_1");
    snprintf(msgs[1].calls[0].name, sizeof msgs[1].calls[0].name, "read_file");
    snprintf(msgs[1].calls[0].arguments, sizeof msgs[1].calls[0].arguments, "{\"path\":\"a.c\"}");
    snprintf(msgs[2].role, sizeof msgs[2].role, "tool");
    snprintf(msgs[2].tool_call_id, sizeof msgs[2].tool_call_id, "call_1");
    snprintf(msgs[2].content, sizeof msgs[2].content, "file content");

    np_llm_tool_t tool = make_tool("read_file", "{}");
    g_response = "{\"choices\":[{\"message\":{\"content\":\"final\"}}]}";
    g_body[0] = 0;
    np_llm_tool_call_t calls[2];
    size_t ncalls = 2;
    char text[256] = {0}, err[256] = {0};
    CHECK(np_openai_chat_tools_ex("https://x.example", NULL, "m", msgs, 3,
                                  &tool, 1, calls, &ncalls, text, sizeof text,
                                  err, sizeof err), "multiturn succeeds");
    CHECK(strstr(g_body, "\"role\":\"tool\"") != NULL, "tool role sent");
    CHECK(strstr(g_body, "\"tool_call_id\":\"call_1\"") != NULL, "tool_call_id sent back");
    CHECK(strstr(g_body, "\"content\":null,\"tool_calls\":[") != NULL,
          "assistant tool_calls sent");
}

static void test_bad_input(void) {
    np_llm_tool_t tool = make_tool("t", "{}");
    np_llm_tool_call_t calls[2];
    size_t ncalls = 2;
    char text[256], err[256];

    g_response = "not json";
    CHECK(!np_openai_chat_tools("https://x.example", NULL, "m", "hi",
                                &tool, 1, calls, &ncalls, text, sizeof text,
                                err, sizeof err), "malformed response rejected");
    CHECK(err[0] != 0, "malformed response has error");

    g_response = "{\"choices\":[{\"message\":{\"content\":null}}]}";
    CHECK(!np_openai_chat_tools("https://x.example", NULL, "m", "hi",
                                &tool, 1, calls, &ncalls, text, sizeof text,
                                err, sizeof err), "empty answer rejected");
}

int main(void) {
    test_request_and_parse();
    test_plain_answer();
    test_multiturn_tool_result();
    test_bad_input();
    printf("test_openai_tools: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
