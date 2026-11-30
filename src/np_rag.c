/*
 * np_rag.c - D2: 项目级 RAG（本地内容级索引 + 检索，行级/偏移级双引用）。
 * 见 np_rag.h。UI-free 纯 C99；只读；不联网；不 spawn。
 */
#include "np_rag.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#endif

#ifdef _WIN32
/* fopen 在 MSVC /W4 下触发 C4996；用 fopen_s 包装（与 np_t8audit.c 一致）。 */
static FILE *rag_fopen(const char *path, const char *mode)
{
    FILE *fp = NULL;
    if (fopen_s(&fp, path, mode) != 0) return NULL;
    return fp;
}
#else
static FILE *rag_fopen(const char *path, const char *mode) { return fopen(path, mode); }
#endif

/* ------------------------------------------------------------ 工具 -- */

/* 大小写不敏感比较（ASCII）；避免依赖 POSIX strncasecmp。 */
static int rag_nicmp(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        int ca = (unsigned char)a[i], cb = (unsigned char)b[i];
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb) return ca - cb;
        if (ca == 0) return 0;
    }
    return 0;
}

/* 大小写不敏感 strstr（ASCII 层面；非 ASCII 字节原样比较）。 */
static const char *rag_strstr_ni(const char *hay, const char *needle)
{
    size_t nl = strlen(needle);
    if (nl == 0) return hay;
    for (; *hay; hay++) {
        if (rag_nicmp(hay, needle, nl) == 0) return hay;
    }
    return NULL;
}

/* token 在文本中大小写不敏感出现次数（简单子串计数）。 */
static unsigned rag_count_token(const char *text, const char *tok)
{
    unsigned cnt = 0;
    size_t tl = strlen(tok);
    if (tl == 0) return 0;
    for (const char *p = text; (p = rag_strstr_ni(p, tok)) != NULL; p += tl)
        cnt++;
    return cnt;
}

static const char *const k_exts[] = {
    ".c", ".h", ".cpp", ".hpp", ".md", ".txt", ".py", ".js", ".ts",
    ".json", ".ini", ".yml", ".yaml", ".cmake", ".rs", ".go", ".java"
};

bool np_rag_ext_allowed(const char *path)
{
    if (!path) return false;
    size_t len = strlen(path);
    for (size_t e = 0; e < sizeof k_exts / sizeof k_exts[0]; e++) {
        size_t el = strlen(k_exts[e]);
        if (len >= el && rag_nicmp(path + len - el, k_exts[e], el) == 0)
            return true;
    }
    return false;
}

/* 排除目录：.git、build*、node_modules、vendor、.vs、out、dist */
static bool rag_dir_excluded(const char *name)
{
    static const char *const k_excl[] = {
        ".git", "node_modules", "vendor", ".vs", "out", "dist"
    };
    for (size_t i = 0; i < sizeof k_excl / sizeof k_excl[0]; i++)
        if (strcmp(name, k_excl[i]) == 0) return true;
    if (rag_nicmp(name, "build", 5) == 0 &&
        (name[5] == '\0' || (name[5] == '-' && name[6] != '\0')))
        return true;                    /* build / build-* */
    return false;
}

/* ------------------------------------------------------------ 分块 -- */

/* 把 [path, 行区间, 字节区间, 文本] 压入索引。文本超长按上限截断
 * （回退到 UTF-8 序列边界，避免切在多字节中间）。 */
static void rag_push_block(np_rag_index_t *idx, const char *path,
                           int ls, int le, size_t boff,
                           const char *text, size_t tlen)
{
    if (idx->nblocks >= NP_RAG_MAX_BLOCKS || tlen == 0) return;
    if (tlen >= NP_RAG_BLOCK_CAP) tlen = NP_RAG_BLOCK_CAP - 1;
    while (tlen > 0 && ((unsigned char)text[tlen] & 0xC0) == 0x80)
        tlen--;
    np_rag_block_t *bk = &idx->b[idx->nblocks];
    memset(bk, 0, sizeof *bk);
    snprintf(bk->file, sizeof bk->file, "%s", path);
    bk->line_start = ls;
    bk->line_end = le;
    bk->byte_off = boff;
    bk->byte_len = tlen;
    memcpy(bk->text, text, tlen);
    bk->text[tlen] = '\0';
    idx->nblocks++;
}

/* 单文件：读入 → 按行分块。行区间 1-based；byte 偏移按原始字节流。
 * 返回 false = 文件跳过（过大/疑似二进制/IO 失败）。 */
static bool rag_index_file(np_rag_index_t *idx, const char *path)
{
    FILE *f = rag_fopen(path, "rb");
    if (!f) { idx->nskipped++; return false; }

    /* 大小检查 + NUL 探测（读入全部，超限即放弃） */
    static char buf[NP_RAG_FILE_MAX + 1];   /* 静态：512KB 免栈 */
    size_t len = fread(buf, 1, NP_RAG_FILE_MAX + 1, f);
    fclose(f);
    if (len > NP_RAG_FILE_MAX) { idx->nskipped++; return false; }
    if (memchr(buf, '\0', len) != NULL) { idx->nskipped++; return false; }

    size_t scan = 0;            /* 当前行首偏移 */
    int lineno = 1;             /* 下一行行号（1-based） */
    int blk_ls = 1;             /* 当前块首行 */
    size_t blk_boff = 0;        /* 当前块首偏移 */
    size_t blk_len = 0;         /* 当前块累计字节 */
    while (scan < len) {
        size_t eol = scan;      /* 行尾（'\n' 位置或 EOF） */
        while (eol < len && buf[eol] != '\n') eol++;
        size_t line_len = eol - scan + (eol < len ? 1 : 0);
        lineno++;
        scan = eol + (eol < len ? 1 : 0);
        blk_len += line_len;
        /* 切块条件：文本量达半块 / 累计 48 行 / 文件结束 */
        if (blk_len >= NP_RAG_BLOCK_CAP / 2 || lineno - blk_ls >= 48 ||
            scan >= len) {
            rag_push_block(idx, path, blk_ls, lineno - 1, blk_boff,
                           buf + blk_boff, blk_len);
            blk_boff = scan;
            blk_len = 0;
            blk_ls = lineno;
        }
        if (idx->nblocks >= NP_RAG_MAX_BLOCKS) return true;  /* 块满即止 */
    }
    idx->nfiles++;
    return true;
}

/* ------------------------------------------------------------ 扫描 -- */

#ifdef _WIN32
static void rag_scan_dir(np_rag_index_t *idx, const char *dir, int depth)
{
    if (depth > NP_RAG_MAX_DEPTH) return;
    if (idx->nfiles >= NP_RAG_MAX_FILES) return;
    char pattern[NP_RAG_PATH_CAP];
    snprintf(pattern, sizeof pattern, "%s/*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        snprintf(idx->error, sizeof idx->error, "目录不可达: %.80s", dir);
        return;
    }
    do {
        const char *name = fd.cFileName;
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
        if (idx->nfiles >= NP_RAG_MAX_FILES) break;
        char sub[NP_RAG_PATH_CAP + 2];
        snprintf(sub, sizeof sub, "%s/%s", dir, name);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!rag_dir_excluded(name))
                rag_scan_dir(idx, sub, depth + 1);
            continue;
        }
        if (!np_rag_ext_allowed(name)) continue;
        if (idx->nfiles >= NP_RAG_MAX_FILES) break;
        rag_index_file(idx, sub);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}
#else
static void rag_scan_dir(np_rag_index_t *idx, const char *dir, int depth)
{
    if (depth > NP_RAG_MAX_DEPTH) return;
    DIR *d = opendir(dir);
    if (!d) {
        snprintf(idx->error, sizeof idx->error, "目录不可达: %.80s", dir);
        return;
    }
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        const char *name = ent->d_name;
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
        if (idx->nfiles >= NP_RAG_MAX_FILES) break;
        char sub[NP_RAG_PATH_CAP + 2];
        snprintf(sub, sizeof sub, "%s/%s", dir, name);
        struct stat st;
        if (stat(sub, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            if (!rag_dir_excluded(name))
                rag_scan_dir(idx, sub, depth + 1);
            continue;
        }
        if (!np_rag_ext_allowed(name)) continue;
        rag_index_file(idx, sub);
    }
    closedir(d);
}
#endif

bool np_rag_init(np_rag_index_t *idx, const char *root)
{
    if (!idx || !root || !root[0] || strlen(root) >= NP_RAG_PATH_CAP)
        return false;
    memset(idx, 0, sizeof *idx);
    snprintf(idx->root, sizeof idx->root, "%s", root);
    return true;
}

bool np_rag_build(np_rag_index_t *idx)
{
    if (!idx || !idx->root[0]) return false;
    /* 重入安全：保留 root，清空统计与块 */
    char root[NP_RAG_PATH_CAP];
    snprintf(root, sizeof root, "%s", idx->root);
    memset(idx, 0, sizeof *idx);
    snprintf(idx->root, sizeof idx->root, "%s", root);

    rag_scan_dir(idx, idx->root, 0);
    return idx->error[0] == '\0' || idx->nfiles > 0;
}

/* ------------------------------------------------------------ 检索 -- */

/* 查询分词：ASCII 字母数字段（小写化）+ 连续非 ASCII（中文）段。 */
static size_t rag_tokenize(const char *q, char toks[][32], size_t max)
{
    size_t n = 0;
    size_t i = 0;
    while (q[i] && n < max) {
        unsigned char c = (unsigned char)q[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_') {
            size_t s = i;
            while (q[i] && (((unsigned char)q[i] >= 'a' && (unsigned char)q[i] <= 'z') ||
                            ((unsigned char)q[i] >= 'A' && (unsigned char)q[i] <= 'Z') ||
                            ((unsigned char)q[i] >= '0' && (unsigned char)q[i] <= '9') ||
                            q[i] == '_'))
                i++;
            size_t l = i - s;
            if (l > 31) l = 31;
            for (size_t k = 0; k < l; k++) {
                char ch = q[s + k];
                toks[n][k] = (ch >= 'A' && ch <= 'Z') ? (char)(ch + 32) : ch;
            }
            toks[n][l] = '\0';
            n++;
        } else if (c >= 0x80) {
            size_t s = i;
            while (i - s < 31 && (unsigned char)q[i] >= 0x80) i++;
            size_t l = i - s;
            memcpy(toks[n], q + s, l);
            toks[n][l] = '\0';
            n++;
        } else {
            i++;
        }
    }
    return n;
}

/* 块内 snippet：取块首（跳过缩进），换行转空格，UTF-8 边界回退。 */
static void rag_make_snippet(const np_rag_block_t *bk, char out[], size_t cap)
{
    const char *src = bk->text;
    while (*src == ' ' || *src == '\t') src++;
    size_t l = strlen(src);
    if (l >= cap) l = cap - 1;
    while (l > 0 && ((unsigned char)src[l] & 0xC0) == 0x80) l--;
    memcpy(out, src, l);
    out[l] = '\0';
    for (char *p = out; *p; p++)
        if (*p == '\n' || *p == '\r') *p = ' ';
}

size_t np_rag_search(const np_rag_index_t *idx, const char *query,
                     np_rag_hit_t *out, size_t cap)
{
    if (!idx || !query || !out || cap == 0) return 0;
    char toks[16][32];
    size_t nt = rag_tokenize(query, toks, 16);
    if (nt == 0) return 0;

    size_t nres = 0;
    for (int i = 0; i < idx->nblocks && nres < cap; i++) {
        const np_rag_block_t *bk = &idx->b[i];
        unsigned score = 0;
        unsigned distinct = 0;
        bool path_hit = false;
        for (size_t t = 0; t < nt; t++) {
            unsigned c = rag_count_token(bk->text, toks[t]);
            if (c > 0) { score += c; distinct++; }
            if (rag_strstr_ni(bk->file, toks[t]) != NULL) path_hit = true;
        }
        if (distinct == 0 && !path_hit) continue;
        score += distinct * 10;                 /* 多词命中加权 */
        if (path_hit) score += 5;               /* 路径/文件名命中加权 */

        np_rag_hit_t *h = &out[nres++];
        h->block = i;
        snprintf(h->file, sizeof h->file, "%s", bk->file);
        h->line_start = bk->line_start;
        h->line_end = bk->line_end;
        h->byte_off = bk->byte_off;
        h->byte_len = bk->byte_len;
        h->score = score;
        rag_make_snippet(bk, h->snippet, sizeof h->snippet);
        /* 插入排序保序（cap ≤ NP_RAG_MAX_RESULTS） */
        for (size_t j = nres - 1; j > 0 && out[j].score > out[j - 1].score; j--) {
            np_rag_hit_t tmp = out[j];
            out[j] = out[j - 1];
            out[j - 1] = tmp;
        }
    }
    return nres;
}

bool np_rag_ref_line(const np_rag_hit_t *hit, char *out, size_t cap)
{
    if (!hit || !out || cap == 0) return false;
    int r;
    if (hit->line_start == hit->line_end)
        r = snprintf(out, cap, "%s:%d", hit->file, hit->line_start);
    else
        r = snprintf(out, cap, "%s:%d-%d", hit->file, hit->line_start,
                     hit->line_end);
    return r >= 0 && (size_t)r < cap;   /* 截断 → fail-closed */
}

bool np_rag_ref_byte(const np_rag_hit_t *hit, char *out, size_t cap)
{
    if (!hit || !out || cap == 0) return false;
    int r = snprintf(out, cap, "%s@%u+%u", hit->file,
                     (unsigned)hit->byte_off, (unsigned)hit->byte_len);
    return r >= 0 && (size_t)r < cap;
}
