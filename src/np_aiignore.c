#include "np_aiignore.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

typedef struct {
    char pat[256];
    bool dir_only;
} np_aiignore_rule;

struct np_aiignore {
    np_aiignore_rule rules[NP_AIIGNORE_MAX];
    size_t count;
    char root[NP_AIIGNORE_PATH_CAP];
    time_t mtime;
    bool loaded;
    np_aiignore_fopen_fn fopen_fn;
    np_aiignore_mtime_fn mtime_fn;
    void *io_user;
};

static void ai_norm(char *s) {
    for (; *s; s++) {
        if (*s == '\\') *s = '/';
        else *s = (char)tolower((unsigned char)*s);
    }
}

/* Wildcard match with '*' (any run) and '?' (exactly one char),
 * case-insensitive. Backtracking, no recursion, bounded by input length. */
static bool ai_wild(const char *pat, const char *s) {
    const char *star = NULL, *mark = NULL, *question = NULL;
    while (*s) {
        if (*pat == '*') {
            star = ++pat;
            mark = s;
            question = NULL;
        } else if (*pat == '?' ||
                   tolower((unsigned char)*pat) == tolower((unsigned char)*s)) {
            if (*pat == '?') question = pat;
            pat++;
            s++;
        } else if (star && (question == NULL || question < star)) {
            pat = star;
            s = ++mark;
            question = NULL;
        } else {
            return false;
        }
    }
    while (*pat == '*') pat++;
    if (*pat == '?') return false;      /* '?' still needs one character */
    return !*pat;
}

static bool ai_add_rule(np_aiignore_t *ig, char *line, size_t n) {
    while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
    while (n && (line[0] == ' ' || line[0] == '\t')) {
        memmove(line, line + 1, n);
        n--;
    }
    if (!n || line[0] == '#') return true;
    bool dir_only = false;
    if (line[n - 1] == '/') { line[--n] = 0; dir_only = true; }
    if (!n || ig->count >= NP_AIIGNORE_MAX) return true;

    np_aiignore_rule *r = &ig->rules[ig->count++];
    snprintf(r->pat, sizeof r->pat, "%s", line);
    ai_norm(r->pat);
    r->dir_only = dir_only;
    return true;
}

bool np_aiignore_set_patterns(np_aiignore_t *ig, const char *text) {
    if (!ig) return false;
    ig->count = 0;
    ig->loaded = false;
    if (!text) return true;
    size_t cap = strlen(text) + 1;
    char *copy = (char *)malloc(cap);
    if (!copy) return false;
    memcpy(copy, text, cap);
    char *cur = copy;
    while (cur && *cur) {
        char *line = cur;
        char *eol = strpbrk(cur, "\r\n");
        size_t n;
        if (eol) {
            *eol = 0;
            n = (size_t)(eol - cur);
            cur = eol + 1;
            while (*cur == '\r' || *cur == '\n') cur++;
        } else {
            n = strlen(cur);
            cur = NULL;
        }
        ai_add_rule(ig, line, n);
    }
    free(copy);
    ig->loaded = true;
    return true;
}

np_aiignore_t *np_aiignore_create(void) {
    np_aiignore_t *ig = (np_aiignore_t *)calloc(1, sizeof *ig);
    return ig;
}

void np_aiignore_destroy(np_aiignore_t *ig) { free(ig); }

void np_aiignore_set_io(np_aiignore_t *ig,
                        np_aiignore_fopen_fn fopen_fn,
                        np_aiignore_mtime_fn mtime_fn,
                        void *user) {
    if (!ig) return;
    ig->fopen_fn = fopen_fn;
    ig->mtime_fn = mtime_fn;
    ig->io_user = user;
    ig->loaded = false;                 /* force a reload with the new IO */
}

static time_t ai_default_mtime(const char *path, void *user) {
    (void)user;
    struct stat st;
    return stat(path, &st) == 0 ? st.st_mtime : 0;
}

bool np_aiignore_load(np_aiignore_t *ig, const char *root) {
    if (!ig) return false;
    if (!root || !*root) root = ".";
    char path[NP_AIIGNORE_PATH_CAP];
    snprintf(path, sizeof path, "%s/.aiignore", root);
    time_t mt = ig->mtime_fn ? ig->mtime_fn(path, ig->io_user)
                             : ai_default_mtime(path, NULL);
    if (ig->loaded && !strcmp(ig->root, root) && ig->mtime == mt) return true;

    snprintf(ig->root, sizeof ig->root, "%s", root);
    ig->mtime = mt;
    ig->count = 0;
    ig->loaded = true;

    FILE *f = ig->fopen_fn ? ig->fopen_fn(path, "rb", ig->io_user)
                           : fopen(path, "rb");
    if (!f) return true;                /* no .aiignore is not an error */
    char line[600];
    while (fgets(line, sizeof line, f)) {
        size_t n = strlen(line);
        if (n >= sizeof line - 1 && line[n - 1] != '\n') {
            int ch;
            while ((ch = fgetc(f)) != EOF && ch != '\n') { }
        }
        ai_add_rule(ig, line, n);
    }
    fclose(f);
    return true;
}

size_t np_aiignore_count(const np_aiignore_t *ig) {
    return ig ? ig->count : 0;
}

static bool ai_match_one(const np_aiignore_t *ig, const char *rel, bool is_dir) {
    const char *slash = strrchr(rel, '/');
    const char *lname = slash ? slash + 1 : rel;

    for (size_t i = 0; i < ig->count; i++) {
        const np_aiignore_rule *r = &ig->rules[i];
        if (r->dir_only && !is_dir) continue;
        const char *p = r->pat;
        if (p[0] == '*' && p[1] == '.') {
            size_t ext = strlen(p + 1), nl = strlen(lname);
            if (nl >= ext && !strcmp(lname + nl - ext, p + 1)) return true;
        } else if (strchr(p, '/')) {
            size_t pl = strlen(p), rl = strlen(rel);
            if (!strcmp(rel, p)) return true;
            if (rl > pl && rel[rl - pl - 1] == '/' && !strcmp(rel + rl - pl, p)) return true;
            if (ai_wild(p, rel)) return true;
        } else if (strchr(p, '*') || strchr(p, '?')) {
            if (ai_wild(p, lname) || ai_wild(p, rel)) return true;
        } else if (!strcmp(lname, p)) {
            return true;
        }
    }
    return false;
}

bool np_aiignore_matches(const np_aiignore_t *ig, const char *path, bool is_dir) {
    if (!ig || !ig->count || !path || !*path) return false;

    char rel[NP_AIIGNORE_PATH_CAP];
    snprintf(rel, sizeof rel, "%s", path);
    ai_norm(rel);
    if (ai_match_one(ig, rel, is_dir)) return true;

    /* Context fragments carry citations like "src/a.c:12" or "a.c:0x10".
     * Match the path portion too, otherwise .aiignore cannot exclude them. */
    char *colon = strrchr(rel, ':');
    if (colon && colon > rel + 1) {
        *colon = 0;
        if (*rel && ai_match_one(ig, rel, is_dir)) return true;
    }
    return false;
}

bool np_aiignore_check(const np_aiignore_t *ig, const char *root,
                       const char *dir, const char *name, bool is_dir) {
    if (!ig || !name) return false;
    size_t n = root ? strlen(root) : 0;
    const char *rd = dir ? dir : "";
    if (n && !strncmp(rd, root, n) && (rd[n] == '/' || rd[n] == '\\')) rd += n + 1;

    char rel[NP_AIIGNORE_PATH_CAP];
    if (rd[0]) snprintf(rel, sizeof rel, "%s/%s", rd, name);
    else snprintf(rel, sizeof rel, "%s", name);
    return np_aiignore_matches(ig, rel, is_dir);
}
