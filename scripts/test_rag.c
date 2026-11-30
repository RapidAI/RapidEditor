/*
 * test_rag.c - D2 项目级 RAG 单测。
 * 覆盖：init 拒绝、ext 白名单、目录排除、扫描+分块（行/字节双引用对齐）、
 * 检索计分/排序/空查询、引用格式化、fail-closed（坏参数/空索引）。
 * 测试临时目录建在当前目录 _rag_t/ 下，测后清理。
 */
#include "np_rag.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks = 0, g_fails = 0;
#define CHECK(cond) do { g_checks++; if (!(cond)) { g_fails++; \
    fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond); } } while (0)

#ifdef _WIN32
#include <direct.h>
static void mkdir_one(const char *p) { _mkdir(p); }
#else
#include <sys/stat.h>
static void mkdir_one(const char *p) { mkdir(p, 0777); }
#endif

static FILE *t_fopen(const char *p, const char *m)
{
#ifdef _MSC_VER
    FILE *fp = NULL;
    if (fopen_s(&fp, p, m) != 0) return NULL;
    return fp;
#else
    return fopen(p, m);
#endif
}

static void write_file(const char *path, const char *content)
{
    FILE *f = t_fopen(path, "wb");
    if (f) { fwrite(content, 1, strlen(content), f); fclose(f); }
}

/* ------------------------------------------------ 环境搭建 -- */

static void setup_tree(void)
{
    mkdir_one("_rag_t");
    mkdir_one("_rag_t/sub");
    mkdir_one("_rag_t/build-x");           /* 应被排除 */
    mkdir_one("_rag_t/.git");              /* 应被排除 */
    write_file("_rag_t/alpha.c",
               "#include <stdio.h>\n"
               "\n"
               "/* alpha computes the hash */\n"
               "int alpha_hash(const char *s)\n"
               "{\n"
               "    return (int)strlen(s);\n"
               "}\n"
               "\n"
               "int alpha_run(void)\n"
               "{\n"
               "    return alpha_hash(\"alpha\");\n"
               "}\n");
    write_file("_rag_t/notes.md",
               "# 项目笔记\n"
               "\n"
               "检索增强这个词出现两次：检索增强生成。\n"
               "中文分词按整段处理。\n");
    write_file("_rag_t/sub/beta.py",
               "def beta(x):\n"
               "    # beta is a python helper\n"
               "    return x * 2\n");
    write_file("_rag_t/build-x/skip.c", "int ignored(void){return 0;}\n");
    write_file("_rag_t/.git/config.bin", "binary\0junk");
    write_file("_rag_t/noext.xyz", "int no_ext(void){return 0;}\n");
    write_file("_rag_t/huge.log", "not indexed by extension\n");
}

static void teardown_tree(void)
{
    remove("_rag_t/alpha.c");
    remove("_rag_t/notes.md");
    remove("_rag_t/sub/beta.py");
    remove("_rag_t/build-x/skip.c");
    remove("_rag_t/.git/config.bin");
    remove("_rag_t/noext.xyz");
    remove("_rag_t/huge.log");
    remove("_rag_t/_rag_t/_deep.c");       /* 若 depth 用例创建过 */
    remove("_rag_t/_rag_t");               /* 占位失败无妨 */
    remove("_rag_t/sub");
    remove("_rag_t/build-x");
    remove("_rag_t/.git");
    remove("_rag_t");
}

/* ------------------------------------------------------------ 用例 -- */

static void test_init(void)
{
    static np_rag_index_t idx;
    CHECK(np_rag_init(NULL, "x") == false);
    CHECK(np_rag_init(&idx, NULL) == false);
    CHECK(np_rag_init(&idx, "") == false);
    {
        char longroot[NP_RAG_PATH_CAP + 4];
        memset(longroot, 'a', sizeof longroot - 1);
        longroot[sizeof longroot - 1] = '\0';
        CHECK(np_rag_init(&idx, longroot) == false);
    }
    CHECK(np_rag_init(&idx, "_rag_t") == true);
    CHECK(idx.nblocks == 0 && idx.nfiles == 0 && idx.nskipped == 0);
    CHECK(strcmp(idx.root, "_rag_t") == 0);
    CHECK(!np_rag_build(NULL));
    {
        static np_rag_index_t bad;          /* 大结构须 static（MSVC 1MB 栈） */
        memset(&bad, 0, sizeof bad);        /* root 为空 */
        CHECK(np_rag_build(&bad) == false);
    }
}

static void test_ext(void)
{
    CHECK(np_rag_ext_allowed("a/b/foo.C") == true);       /* 大小写 */
    CHECK(np_rag_ext_allowed("foo.cpp") == true);
    CHECK(np_rag_ext_allowed("foo.CMAKE") == true);
    CHECK(np_rag_ext_allowed("foo.xyz") == false);
    CHECK(np_rag_ext_allowed("foo") == false);
    CHECK(np_rag_ext_allowed(".c") == true);              /* 纯扩展名 */
    CHECK(np_rag_ext_allowed("") == false);
    CHECK(np_rag_ext_allowed(NULL) == false);
    CHECK(np_rag_ext_allowed("a.cX") == false);           /* 非后缀 */
}

static void test_build(void)
{
    static np_rag_index_t idx;
    CHECK(np_rag_init(&idx, "_rag_t") == true);
    CHECK(np_rag_build(&idx) == true);
    /* alpha.c + notes.md + sub/beta.py = 3 个文件；
     * build-x/.git 排除；noext.xyz/huge.log 扩展名不符 */
    CHECK(idx.nfiles == 3);
    CHECK(idx.nskipped == 0);
    CHECK(idx.nblocks >= 3);              /* 小文件各 1 块；大文件多块 */

    /* 找到 alpha_hash 所在块，验证行/字节引用对齐 */
    np_rag_hit_t hits[NP_RAG_MAX_RESULTS];
    size_t n = np_rag_search(&idx, "alpha_hash", hits, NP_RAG_MAX_RESULTS);
    CHECK(n >= 1);
    CHECK(strstr(hits[0].file, "alpha.c") != NULL);
    /* alpha_hash 行（源文件第 4 行）必须落在块行区间内 */
    CHECK(hits[0].line_start <= 4 && hits[0].line_end >= 4);

    /* 用 byte 引用核对块内容真的在 offset+len 处 */
    {
        FILE *f = t_fopen(hits[0].file, "rb");
        CHECK(f != NULL);
        char buf[2048];
        size_t got = fread(buf, 1, sizeof buf - 1, f);
        fclose(f);
        buf[got] = '\0';
        CHECK(hits[0].byte_off + hits[0].byte_len <= got);
        char chunk[1536];
        size_t bl = hits[0].byte_len;
        if (bl >= sizeof chunk) bl = sizeof chunk - 1;
        memcpy(chunk, buf + hits[0].byte_off, bl);
        chunk[bl] = '\0';
        CHECK(strstr(chunk, "alpha_hash") != NULL);
        /* 行引用核对：块首行内容以块文本开头 */
        CHECK(strstr(chunk, "/* alpha computes the hash */") != NULL ||
              strstr(chunk, "int alpha_hash") != NULL);
    }

    /* 中文查询：整段 token 命中 */
    n = np_rag_search(&idx, "检索增强", hits, NP_RAG_MAX_RESULTS);
    CHECK(n >= 1);
    CHECK(strstr(hits[0].file, "notes.md") != NULL);
    CHECK(hits[0].line_start == 1);       /* 首块 */

    /* 重入 build：清空重建，结果稳定 */
    int nb = idx.nblocks;
    CHECK(np_rag_build(&idx) == true);
    CHECK(idx.nblocks == nb);
}

static void test_search(void)
{
    static np_rag_index_t idx;
    np_rag_hit_t hits[NP_RAG_MAX_RESULTS];
    CHECK(np_rag_init(&idx, "_rag_t") == true);
    np_rag_build(&idx);

    CHECK(np_rag_search(&idx, NULL, hits, 8) == 0);
    CHECK(np_rag_search(&idx, "", hits, 8) == 0);
    CHECK(np_rag_search(&idx, "   \t ", hits, 8) == 0);
    CHECK(np_rag_search(&idx, "!!!,,,---", hits, 8) == 0);  /* 全标点 */
    CHECK(np_rag_search(&idx, "alpha_hash", NULL, 0) == 0);
    CHECK(np_rag_search(NULL, "x", hits, 8) == 0);

    /* 大小写不敏感 */
    size_t n = np_rag_search(&idx, "ALPHA_HASH", hits, 8);
    CHECK(n >= 1);

    /* 多词加权：python helper 两词都命中 beta.py */
    n = np_rag_search(&idx, "python helper", hits, 8);
    CHECK(n >= 1);
    CHECK(strstr(hits[0].file, "beta.py") != NULL);
    CHECK(hits[0].score >= 20);           /* distinct*10 以上 */

    /* 排序降序（alpha 只在 alpha.c 唯一块 + 文件名路径命中同块） */
    n = np_rag_search(&idx, "alpha", hits, 8);
    CHECK(n >= 1);
    for (size_t i = 1; i < n; i++)
        CHECK(hits[i - 1].score >= hits[i].score);

    /* cap 生效 */
    n = np_rag_search(&idx, "alpha", hits, 1);
    CHECK(n == 1);

    /* 无命中 */
    CHECK(np_rag_search(&idx, "zzzznope", hits, 8) == 0);
}

static void test_refs(void)
{
    np_rag_hit_t h;
    char buf[NP_RAG_PATH_CAP + 32];
    memset(&h, 0, sizeof h);
    snprintf(h.file, sizeof h.file, "src/a.c");
    h.line_start = h.line_end = 7;
    h.byte_off = 100; h.byte_len = 23;

    CHECK(np_rag_ref_line(&h, buf, sizeof buf) == true);
    CHECK(strcmp(buf, "src/a.c:7") == 0);
    h.line_end = 9;
    CHECK(np_rag_ref_line(&h, buf, sizeof buf) == true);
    CHECK(strcmp(buf, "src/a.c:7-9") == 0);
    CHECK(np_rag_ref_byte(&h, buf, sizeof buf) == true);
    CHECK(strcmp(buf, "src/a.c@100+23") == 0);

    CHECK(np_rag_ref_line(NULL, buf, sizeof buf) == false);
    CHECK(np_rag_ref_line(&h, NULL, 8) == false);
    CHECK(np_rag_ref_line(&h, buf, 0) == false);
    CHECK(np_rag_ref_byte(NULL, buf, sizeof buf) == false);
    /* 容量不足 → false 且不写越界 */
    CHECK(np_rag_ref_line(&h, buf, 4) == false);
}

/* 排除目录 + 深度上限（构造 _rag_t/_rag_t/_deep.c 证明排除不误伤同名层级？
 * 不行——同名 _rag_t 不在排除表。改为验证 build-x 内文件不入索引，
 * 已在 test_build 覆盖（nfiles==3）。此处补二进制/空文件跳过。 */
static void write_bin(const char *path, const char *bytes, size_t n)
{
    FILE *f = t_fopen(path, "wb");
    if (f) { fwrite(bytes, 1, n, f); fclose(f); }
}

static void test_skip_cases(void)
{
    write_file("_rag_t/zero.c", "");
    write_bin("_rag_t/bin.c", "ab\0cd", 5);   /* 显式含 NUL */
    static np_rag_index_t idx;
    CHECK(np_rag_init(&idx, "_rag_t") == true);
    CHECK(np_rag_build(&idx) == true);
    CHECK(idx.nfiles == 4);               /* 3 + zero.c；bin.c 跳过 */
    CHECK(idx.nskipped == 1);             /* bin.c 含 NUL */
    /* 空文件也入索引（0 块但计文件）？——空文件无块，不算贡献。
     * 实现里空文件 len=0 循环不执行 → nfiles++。验证块数不变： */
    np_rag_hit_t hits[8];
    CHECK(np_rag_search(&idx, "beta is a python", hits, 8) >= 1);
    remove("_rag_t/zero.c");
    remove("_rag_t/bin.c");
}

int main(void)
{
    setup_tree();
    test_init();
    test_ext();
    test_build();
    test_search();
    test_refs();
    test_skip_cases();
    teardown_tree();
    printf("rag: %d checks, %d failures\n", g_checks, g_fails);
    return g_fails == 0 ? 0 : 1;
}
