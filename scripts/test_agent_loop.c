/* Unit tests for the agent loop: tool dispatch and multi-turn feedback. */
#include "np_agent_loop.h"
#include "np_net.h"
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails = 0, checks = 0;
#define CHECK(c, m) do { checks++; if (!(c)) { printf("FAIL: %s\n", m); fails++; } } while (0)

static char g_bodies[8][32768];
static int g_nbodies;
static const char *g_script[8];
static int g_script_n;
static int g_exec_count;
static bool g_exec_fail;

char *np_net_post_json(const char *url, const char *bearer, const char *body,
                       const np_net_opts *o, int *status_out) {
    (void)url; (void)bearer; (void)o;
    if (g_nbodies < 8) snprintf(g_bodies[g_nbodies], sizeof g_bodies[0], "%s", body ? body : "");
    g_nbodies++;
    if (status_out) *status_out = 200;
    int idx = g_nbodies - 1;
    const char *r = idx < g_script_n ? g_script[idx] : g_script[g_script_n - 1];
    return r ? strdup(r) : NULL;
}


char *np_net_get_json(const char *url, const char *bearer,
                      const np_net_opts *o, int *status_out) {
    (void)url; (void)bearer; (void)o;
    if (status_out) *status_out = 200;
    return NULL;
}

bool np_net_post_json_stream(const char *url, const char *bearer, const char *body,
                             const np_net_opts *o, int *status_out,
                             bool (*chunk_cb)(const char *, size_t, void *), void *user) {
    (void)url; (void)bearer; (void)body; (void)o; (void)chunk_cb; (void)user;
    if (status_out) *status_out = 200;
    return false;
}

static void reset(void) {
    memset(g_bodies, 0, sizeof g_bodies);
    g_nbodies = 0;
    g_script_n = 0;
    g_exec_count = 0;
    g_exec_fail = false;
}

static void script(const char *s) {
    if (g_script_n < 8) g_script[g_script_n++] = s;
}

static bool exec_ok(const char *args, char *out, size_t cap,
                    char *err, size_t err_cap, void *user) {
    (void)err; (void)err_cap; (void)user;
    g_exec_count++;
    CHECK(strstr(args, "\"path\":\"a.c\"") != NULL, "executor received arguments");
    snprintf(out, cap, "%s", "file-content");
    return true;
}

static bool exec_bad(const char *args, char *out, size_t cap,
                     char *err, size_t err_cap, void *user) {
    (void)args; (void)out; (void)cap; (void)user;
    g_exec_count++;
    snprintf(err, err_cap, "%s", "boom");
    return false;
}

static np_llm_tool_t make_tool(void) {
    np_llm_tool_t t;
    memset(&t, 0, sizeof t);
    snprintf(t.name, sizeof t.name, "read_file");
    snprintf(t.description, sizeof t.description, "read a file");
    snprintf(t.parameters_json, sizeof t.parameters_json, "{\"type\":\"object\"}");
    return t;
}

static const char *CALL =
    "{\"choices\":[{\"message\":{\"content\":null,\"tool_calls\":["
    "{\"id\":\"call_1\",\"type\":\"function\",\"function\":{\"name\":\"read_file\","
    "\"arguments\":\"{\\\"path\\\":\\\"a.c\\\"}\"}}]}}]}";
static const char *FINAL =
    "{\"choices\":[{\"message\":{\"content\":\"all done\"}}]}";

static void test_two_turns(void) {
    reset();
    script(CALL);
    script(FINAL);

    np_agent_loop_t *l = np_agent_loop_create();
    CHECK(l != NULL, "create loop");
    CHECK(np_agent_loop_bind(l, "read_file", exec_ok, NULL), "bind tool");
    CHECK(np_agent_loop_bound_count(l) == 1, "one binding");

    np_llm_tool_t tool = make_tool();
    char out[512] = {0}, err[256] = {0};
    CHECK(np_agent_loop_run(l, "https://x.example", NULL, "m", "read a.c",
                            &tool, 1, 8, out, sizeof out, err, sizeof err),
          "loop succeeds");
    CHECK(!strcmp(out, "all done"), "final text returned");
    CHECK(g_exec_count == 1, "tool executed exactly once");
    CHECK(g_nbodies == 2, "two model turns");
    CHECK(strstr(g_bodies[1], "\"role\":\"tool\"") != NULL, "result fed back as tool message");
    CHECK(strstr(g_bodies[1], "\"tool_call_id\":\"call_1\"") != NULL, "call id fed back");
    CHECK(strstr(g_bodies[1], "file-content") != NULL, "result content fed back");
    np_agent_loop_destroy(l);
}

static void test_unbound_tool(void) {
    reset();
    script(CALL);
    np_agent_loop_t *l = np_agent_loop_create();
    np_llm_tool_t tool = make_tool();
    char out[512], err[256] = {0};
    CHECK(!np_agent_loop_run(l, "https://x.example", NULL, "m", "read a.c",
                             &tool, 1, 8, out, sizeof out, err, sizeof err),
          "unbound tool fails closed");
    CHECK(strstr(err, "未绑定") != NULL, "unbound error explains why");
    CHECK(g_exec_count == 0, "nothing executed");
    np_agent_loop_destroy(l);
}

static void test_exec_failure(void) {
    reset();
    script(CALL);
    np_agent_loop_t *l = np_agent_loop_create();
    CHECK(np_agent_loop_bind(l, "read_file", exec_bad, NULL), "bind failing tool");
    np_llm_tool_t tool = make_tool();
    char out[512], err[256] = {0};
    CHECK(!np_agent_loop_run(l, "https://x.example", NULL, "m", "read a.c",
                             &tool, 1, 8, out, sizeof out, err, sizeof err),
          "execution failure is reported");
    CHECK(strstr(err, "boom") != NULL, "executor error surfaced");
    np_agent_loop_destroy(l);
}

static void test_round_cap(void) {
    reset();
    script(CALL);
    script(CALL);
    script(CALL);
    np_agent_loop_t *l = np_agent_loop_create();
    CHECK(np_agent_loop_bind(l, "read_file", exec_ok, NULL), "bind tool");
    np_llm_tool_t tool = make_tool();
    char out[512], err[256] = {0};
    CHECK(!np_agent_loop_run(l, "https://x.example", NULL, "m", "read a.c",
                             &tool, 1, 3, out, sizeof out, err, sizeof err),
          "round limit stops the loop");
    CHECK(strstr(err, "上限") != NULL, "round limit error");
    CHECK(g_exec_count == 3, "no extra execution past the cap");
    np_agent_loop_destroy(l);
}

int main(void) {
    test_two_turns();
    test_unbound_tool();
    test_exec_failure();
    test_round_cap();
    printf("test_agent_loop: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
