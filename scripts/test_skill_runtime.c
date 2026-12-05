/* Batch 7: installed Skills routed as capability tools. */
#include "np_skill_runtime.h"
#include "np_net.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* np_agent_loop links np_openai.c; these stubs keep the skill test local. */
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

#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#include <sys/stat.h>
#define MKDIR(p) mkdir(p, 0755)
#endif

static int g_pass = 0, g_fail = 0;
#define CHECK(c) do { if (c) { ++g_pass; } else { \
    fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

static void write_skill(const char *dir) {
    char path[400];
#ifdef _WIN32
    snprintf(path, sizeof path, "%s\\SKILL.md", dir);
#else
    snprintf(path, sizeof path, "%s/SKILL.md", dir);
#endif
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fputs("name: demo\nversion: 1.0\ndescription: demo skill for tests\nentry: none\n", f);
    fclose(f);
}

static bool routed(np_registry_t *reg, const char *id) {
    char ids[32][80];
    size_t n = np_registry_route(reg, "demo skill", 1 << 20, 32, ids, 32);
    for (size_t i = 0; i < n; ++i)
        if (strcmp(ids[i], id) == 0) return true;
    return false;
}

int main(void) {
    const char *root = "skill_runtime_test";
    const char *src = "skill_runtime_test_src";
    MKDIR(root); MKDIR(src);
    write_skill(src);

    np_skill_store_t *st = np_skill_store_open(root);
    np_skill_t installed;
    memset(&installed, 0, sizeof installed);
    np_skill_status_t is = np_skill_install(st, src, NULL, NULL, &installed);
    if (is != NP_SKILL_OK) fprintf(stderr, "install status: %s\n", np_skill_status_name(is));
    CHECK(is == NP_SKILL_OK);
    CHECK(strcmp(np_skill_store_root(st), root) == 0);

    np_registry_t *reg = np_registry_create();
    np_agent_loop_t *loop = np_agent_loop_create();
    np_skill_runtime_t *rt = np_skill_runtime_create(st, reg, loop);
    CHECK(rt != NULL);
    CHECK(np_skill_runtime_sync(rt) == 1);

    const np_tool_desc_t *d = np_registry_get(reg, "skill:demo");
    CHECK(d != NULL);
    if (d) {
        CHECK(d->kind == NP_TOOL_SKILL);
        CHECK(d->risk == NP_RISK_EXEC);      /* fail-closed classification */
        CHECK(d->authorized);
        CHECK(d->health);
    }
    CHECK(np_agent_loop_bound_count(loop) == 1);
    CHECK(routed(reg, "skill:demo"));

    char out[2048], err[256];
    out[0] = 0; err[0] = 0;
    CHECK(np_skill_runtime_invoke(rt, "skill:demo", out, sizeof out, err, sizeof err));
    CHECK(strstr(out, "demo skill for tests") != NULL);

    /* Disabling a skill withdraws it from both routing and execution. */
    CHECK(np_skill_set_enabled(st, "demo", false) == NP_SKILL_OK);
    CHECK(np_skill_runtime_sync(rt) == 0);
    CHECK(!routed(reg, "skill:demo"));
    CHECK(!np_skill_runtime_invoke(rt, "skill:demo", out, sizeof out, err, sizeof err));

    /* Uninstall leaves nothing behind in the registry. */
    CHECK(np_skill_set_enabled(st, "demo", true) == NP_SKILL_OK);
    CHECK(np_skill_runtime_sync(rt) == 1);
    CHECK(np_skill_uninstall(st, "demo") == NP_SKILL_OK);
    CHECK(np_skill_runtime_sync(rt) == 0);
    CHECK(!routed(reg, "skill:demo"));

    np_skill_runtime_destroy(rt);
    np_agent_loop_destroy(loop);
    np_registry_destroy(reg);
    np_skill_store_close(st);
#ifdef _WIN32
    remove("skill_runtime_test\\installed.json");
    _rmdir("skill_runtime_test");
    remove("skill_runtime_test_src\\SKILL.md");
    _rmdir("skill_runtime_test_src");
#else
    remove("skill_runtime_test/installed.json");
    rmdir("skill_runtime_test");
    remove("skill_runtime_test_src/SKILL.md");
    rmdir("skill_runtime_test_src");
#endif
    printf("test_skill_runtime: %d checks, %d failures\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
