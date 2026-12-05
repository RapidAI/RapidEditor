/* Unit tests for the shared .aiignore implementation. */
#include "np_aiignore.h"
#include <stdio.h>
#include <string.h>

static int fails = 0, checks = 0;
#define CHECK(c, m) do { checks++; if (!(c)) { printf("FAIL: %s\n", m); fails++; } } while (0)

static void test_rules(void) {
    np_aiignore_t *ig = np_aiignore_create();
    CHECK(ig != NULL, "create");
    if (!ig) return;

    CHECK(np_aiignore_set_patterns(ig,
        "# a comment\n"
        "\n"
        "   \n"
        "build/\n"
        "*.bin\n"
        "secret?.txt\n"
        "docs/private.md\n"
        "CACHE.TXT\n"), "set patterns");
    CHECK(np_aiignore_count(ig) == 5, "comments and blanks skipped");

    CHECK(np_aiignore_matches(ig, "a.bin", false), "*.ext suffix");
    CHECK(np_aiignore_matches(ig, "notes/firmware.bin", false), "*.ext at depth");
    CHECK(!np_aiignore_matches(ig, "a.binary", false), "*.ext is a real suffix");

    CHECK(np_aiignore_matches(ig, "build", true), "dir/ matches directory");
    CHECK(!np_aiignore_matches(ig, "build", false), "dir/ does not match file");
    CHECK(np_aiignore_matches(ig, "out/build", true), "dir/ at any depth");

    CHECK(np_aiignore_matches(ig, "secret1.txt", false), "? single char");
    CHECK(np_aiignore_matches(ig, "secretX.txt", false), "? any char");
    CHECK(!np_aiignore_matches(ig, "secret12.txt", false), "? is exactly one char");

    CHECK(np_aiignore_matches(ig, "docs/private.md", false), "slash path exact");
    CHECK(np_aiignore_matches(ig, "root/docs/private.md", false), "slash path suffix");
    CHECK(!np_aiignore_matches(ig, "other/private.md", false), "slash path not loose");

    CHECK(np_aiignore_matches(ig, "cache.txt", false), "case insensitive");
    CHECK(np_aiignore_matches(ig, "docs\\private.md", false), "backslash normalized");

    /* context fragments use citations, not bare paths */
    CHECK(np_aiignore_matches(ig, "a.bin:12", false), "citation path is matched");
    CHECK(np_aiignore_matches(ig, "docs/private.md:0x10", false), "offset citation matched");

    CHECK(np_aiignore_check(ig, "C:/work", "C:/work/docs", "private.md", false),
          "check() with root prefix");
    CHECK(!np_aiignore_check(ig, "C:/work", "C:/other", "safe.txt", false),
          "check() non-match");

    np_aiignore_destroy(ig);
}

static void test_empty_and_null(void) {
    np_aiignore_t *ig = np_aiignore_create();
    CHECK(np_aiignore_count(ig) == 0, "empty instance");
    CHECK(!np_aiignore_matches(ig, "anything", false), "no rules matches nothing");
    CHECK(!np_aiignore_matches(NULL, "x", false), "NULL instance safe");
    CHECK(!np_aiignore_check(NULL, ".", "", "x", false), "NULL check safe");
    CHECK(np_aiignore_load(NULL, ".") == false, "NULL load safe");
    np_aiignore_destroy(ig);
}

static void test_rule_cap(void) {
    char big[8192];
    size_t n = 0;
    for (int i = 0; i < 400; i++)
        n += (size_t)snprintf(big + n, sizeof big - n, "p%d.txt\n", i);
    np_aiignore_t *ig = np_aiignore_create();
    CHECK(np_aiignore_set_patterns(ig, big), "set many rules");
    CHECK(np_aiignore_count(ig) == NP_AIIGNORE_MAX, "rule count capped");
    CHECK(np_aiignore_matches(ig, "p399.txt", false) == false, "overflow rule ignored");
    np_aiignore_destroy(ig);
}

int main(void) {
    test_rules();
    test_empty_and_null();
    test_rule_cap();
    printf("test_aiignore: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
