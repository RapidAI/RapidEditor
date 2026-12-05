/* Batch 6: MCP runtime wiring tests.
 * 编译: cl -std:c11 -Isrc scripts\test_mcp_runtime.c src\np_mcp_runtime.c
 *            src\np_mcp.c src\np_capability.c src\np_agent_loop.c
 *            src\np_openai.c src\np_json.c
 * 纯本地：transport 与 secret 全部注入。
 */
#include "np_mcp_runtime.h"
#include "np_net.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* np_agent_loop links np_openai.c; these stubs keep the runtime test local. */
char *np_net_post_json(const char *url, const char *bearer, const char *body,
                       const np_net_opts *o, int *status_out) {
    (void)url; (void)bearer; (void)body; (void)o;
    if (status_out) *status_out = 0;
    return NULL;
}
char *np_net_get_json(const char *url, const char *bearer,
                      const np_net_opts *o, int *status_out) {
    (void)url; (void)bearer; (void)o;
    if (status_out) *status_out = 0;
    return NULL;
}
bool np_net_post_json_stream(const char *url, const char *bearer, const char *body,
                             const np_net_opts *o, int *status_out,
                             bool (*chunk_cb)(const char *, size_t, void *), void *user) {
    (void)url; (void)bearer; (void)body; (void)o; (void)chunk_cb; (void)user;
    if (status_out) *status_out = 0;
    return false;
}

static int g_pass = 0, g_fail = 0;
#define CHECK(c) do { if (c) { ++g_pass; } else { \
    fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

static void cpy(char *d, size_t cap, const char *s) {
    if (!d || cap == 0) return;
    size_t i = 0;
    if (s) for (; i + 1 < cap && s[i]; ++i) d[i] = s[i];
    d[i] = 0;
}

typedef struct {
    const char *tools_reply;
    const char *call_reply;
    bool        ping_ok;
    int         calls;
    char        last_req[2048];
} mock_t;

static bool mock_transport(const np_mcp_server_t *srv, const char *req,
                           char *out, size_t cap, void *user) {
    (void)srv;
    mock_t *m = (mock_t *)user;
    ++m->calls;
    cpy(m->last_req, sizeof m->last_req, req);
    if (strstr(req, "tools/list")) {
        cpy(out, cap, m->tools_reply);
    } else if (strstr(req, "tools/call")) {
        cpy(out, cap, m->call_reply);
    } else if (strstr(req, "ping")) {
        cpy(out, cap, m->ping_ok
            ? "{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{}}"
            : "{\"jsonrpc\":\"2.0\",\"id\":2,\"error\":{\"code\":-1}}");
    } else {
        cpy(out, cap, "{}");
    }
    return true;
}
static const char *mock_resolve(const char *ref, void *user) {
    (void)ref; (void)user; return "RESOLVED-TOKEN";
}

static np_mcp_server_t base_server(void) {
    np_mcp_server_t s;
    memset(&s, 0, sizeof s);
    cpy(s.name, sizeof s.name, "kb");
    s.transport = NP_MCP_HTTP;
    s.enabled = true;
    s.timeout_sec = 15;
    cpy(s.endpoint, sizeof s.endpoint, "https://kb.example.com/mcp");
    cpy(s.auth_ref, sizeof s.auth_ref, "keychain:rapideditor/mcp/kb");
    cpy(s.domain_allow, sizeof s.domain_allow, "kb.example.com");
    return s;
}

/* Three tools: a narrow read tool, a write tool with empty description, and
 * a tool whose intent cannot be derived at all. */
static const char *TOOLS_REPLY =
    "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"tools\":["
    "{\"name\":\"read_note\",\"description\":\"read a note from the knowledge base\"},"
    "{\"name\":\"write_file\",\"description\":\"\"},"
    "{\"name\":\"mystery_tool\",\"description\":\"\"}"
    "]}}";
static const char *CALL_REPLY =
    "{\"jsonrpc\":\"2.0\",\"id\":3,\"result\":{\"content\":["
    "{\"type\":\"text\",\"text\":\"mail bob@example.com phone 13812345678 ok\"}"
    "]}}";

static bool routed(np_registry_t *reg, const char *id, const char *query) {
    char ids[32][80];
    size_t n = np_registry_route(reg, query, 1 << 20, 32, ids, 32);
    for (size_t i = 0; i < n; ++i)
        if (strcmp(ids[i], id) == 0) return true;
    return false;
}

static void t_derive(void) {
    np_mcp_server_t s = base_server();
    s.health = true;

    np_mcp_tool_t t;
    np_tool_desc_t d;
    memset(&t, 0, sizeof t);
    cpy(t.name, sizeof t.name, "write_file");       /* description is empty */
    t.write_tool = true; t.enabled = true;
    CHECK(np_mcp_runtime_derive(&s, &t, &d));
    CHECK(strcmp(d.id, "mcp:kb:write_file") == 0);
    CHECK(d.kind == NP_TOOL_MCP);
    CHECK(d.risk != NP_RISK_READONLY);              /* fail-closed */
    CHECK(d.risk == NP_RISK_WRITE);
    CHECK(!d.authorized);                           /* needs explicit grant */

    memset(&t, 0, sizeof t);
    cpy(t.name, sizeof t.name, "mystery_tool");
    t.enabled = true;
    CHECK(np_mcp_runtime_derive(&s, &t, &d));
    CHECK(d.risk == NP_RISK_EXEC);
    CHECK(d.scopes == NP_SCOPE_NONE);
    CHECK(!d.authorized);

    memset(&t, 0, sizeof t);
    cpy(t.name, sizeof t.name, "read_note");
    cpy(t.description, sizeof t.description, "read a note");
    t.enabled = true;
    CHECK(np_mcp_runtime_derive(&s, &t, &d));
    CHECK(d.risk == NP_RISK_READONLY);
    CHECK(d.scopes & NP_SCOPE_FS_READ);
    CHECK(d.authorized);

    /* Invalid namespace characters are rejected, not normalized away. */
    memset(&t, 0, sizeof t);
    cpy(t.name, sizeof t.name, "bad:name/with space");
    CHECK(!np_mcp_runtime_derive(&s, &t, &d));
    memset(&t, 0, sizeof t);
    cpy(t.name, sizeof t.name, "ok");
    np_mcp_server_t bad = s;
    cpy(bad.name, sizeof bad.name, "bad server");
    CHECK(!np_mcp_runtime_derive(&bad, &t, &d));

    /* An unhealthy server never pre-authorizes a tool. */
    np_mcp_server_t down = s;
    down.health = false;
    memset(&t, 0, sizeof t);
    cpy(t.name, sizeof t.name, "read_note");
    cpy(t.description, sizeof t.description, "read a note");
    CHECK(np_mcp_runtime_derive(&down, &t, &d));
    CHECK(!d.authorized);
}

static void t_runtime(void) {
    np_mcp_store_t *st = np_mcp_store_create();
    np_registry_t *reg = np_registry_create();
    np_agent_loop_t *loop = np_agent_loop_create();
    np_mcp_runtime_t *rt = np_mcp_runtime_create(st, reg, loop);
    mock_t mock;
    memset(&mock, 0, sizeof mock);
    mock.tools_reply = TOOLS_REPLY;
    mock.call_reply = CALL_REPLY;
    mock.ping_ok = true;
    np_mcp_runtime_set_transport(rt, mock_transport, mock_resolve, &mock);

    np_mcp_server_t s = base_server();
    CHECK(np_mcp_add(st, &s) == NP_MCP_OK);
    CHECK(!np_mcp_get(st, "kb")->allow_write);   /* default: fail closed */

    size_t n = np_mcp_runtime_discover_all(rt);
    CHECK(n == 3);
    CHECK(np_mcp_tool_count(st, "kb") == 3);
    CHECK(np_registry_count(reg) == 3);
    CHECK(np_agent_loop_bound_count(loop) == 3);
    CHECK(strstr(mock.last_req, "tools/list") != NULL || mock.calls >= 2);

    CHECK(routed(reg, "mcp:kb:read_note", "read note"));
    CHECK(!routed(reg, "mcp:kb:write_file", "write file"));
    CHECK(!routed(reg, "mcp:kb:mystery_tool", "mystery tool"));

    /* Untrusted output must be sanitized at the context boundary. */
    char out[512], err[256];
    out[0] = 0; err[0] = 0;
    CHECK(np_mcp_runtime_invoke(rt, "mcp:kb:read_note", "{}",
                                out, sizeof out, err, sizeof err));
    CHECK(strstr(out, "[EMAIL]") != NULL);
    CHECK(strstr(out, "[PHONE]") != NULL);
    CHECK(strstr(out, "bob@") == NULL);
    CHECK(strstr(out, "13812345678") == NULL);
    CHECK(strstr(mock.last_req, "tools/call") != NULL);

    /* Registry refuses write tools on a server without allow_write, both
     * directly and through the qualified-id invoke path. */
    out[0] = 0; err[0] = 0;
    CHECK(!np_mcp_runtime_invoke(rt, "mcp:kb:write_file", "{}",
                                 out, sizeof out, err, sizeof err));
    CHECK(strstr(err, "eligible") != NULL);
    CHECK(np_mcp_call(st, "kb", "write_file", "{}",
                      mock_transport, mock_resolve, &mock,
                      out, sizeof out) == NP_MCP_ERR_WRITE_DENIED);
    /* An explicit grant must not override the server-level write ban. */
    CHECK(!np_mcp_runtime_set_authorized(rt, "mcp:kb:write_file", true));
    CHECK(!np_registry_get(reg, "mcp:kb:write_file")->authorized);

    /* Disabling a discovered tool withdraws it from routing and execution. */
    CHECK(np_mcp_set_tool_enabled(st, "kb", "read_note", false));
    CHECK(np_mcp_runtime_sync(rt) == 2);
    CHECK(!routed(reg, "mcp:kb:read_note", "read note"));
    CHECK(!np_mcp_runtime_invoke(rt, "mcp:kb:read_note", "{}",
                                 out, sizeof out, err, sizeof err));

    /* Health failures withdraw every tool from the server. */
    mock.ping_ok = false;
    CHECK(np_mcp_runtime_health_all(rt) == 0);
    CHECK(!np_mcp_get(st, "kb")->health);
    CHECK(np_mcp_runtime_sync(rt) == 0);
    CHECK(!routed(reg, "mcp:kb:read_note", "read note"));

    np_mcp_runtime_destroy(rt);
    np_agent_loop_destroy(loop);
    np_registry_destroy(reg);
    np_mcp_store_destroy(st);
}

int main(void) {
    t_derive();
    t_runtime();
    printf("test_mcp_runtime: %d checks, %d failures\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
