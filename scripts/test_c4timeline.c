/* test_c4timeline.c — C4 持久化 AI 时间线单测。
 * 覆盖：记录/环形淘汰/清洗/快照写入与回读（真文件，临时目录）/
 * 搜索（大小写不敏感）/检查点 fail-closed 拒绝路径/持久化 roundtrip + 拒绝路径。
 * runIn = repo（快照写临时目录，测后清理）。
 */
#include "np_c4timeline.h"
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#define RMDIR(d) _rmdir(d)
#define MKDIR(d) _mkdir(d)
#else
#include <sys/stat.h>
#define RMDIR(d) rmdir(d)
#define MKDIR(d) mkdir(d, 0777)
#endif

static int checks = 0, fails = 0;
#define CHECK(x) do { ++checks; if (!(x)) { \
    printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); ++fails; } } while (0)

#define CKPT_DIR "_t4ck_tmp"

static void cleanup_ckpt(void)
{
    /* 删掉目录里的 c4ck_* 文件后删目录 */
    for (int i = 0; i < 40; i++) {
        char p[128];
        snprintf(p, sizeof p, CKPT_DIR "/c4ck_%d.tmp", i);
        (void)remove(p);
    }
    RMDIR(CKPT_DIR);
}

/* ------------------------------------------------------------ 记录 -- */
static void test_record(void)
{
    np_c4_timeline_t tl;
    np_c4_init(&tl);
    CHECK(tl.n == 0);

    CHECK(np_c4_record(&tl, NULL, "report.md", 7, "AI", "AI 面板应用",
                       41, "before text", 11, 1000));
    CHECK(tl.n == 1);
    CHECK(tl.e[0].ts == 1000);
    CHECK(tl.e[0].uid == 7);
    CHECK(strcmp(tl.e[0].doc_name, "report.md") == 0);
    CHECK(strcmp(tl.e[0].source, "AI") == 0);
    CHECK(tl.e[0].rev_before == 41);
    CHECK(tl.e[0].before_len == 11);
    CHECK(tl.e[0].hash16[0] != '\0' && strlen(tl.e[0].hash16) == 16);
    CHECK(tl.e[0].ckpt[0] == '\0');            /* 无 ckpt_dir → 无快照 */

    /* newest-first */
    CHECK(np_c4_record(&tl, NULL, "old.md", 8, "C1", "MD 大纲改写",
                       40, "x", 1, 900));
    CHECK(tl.n == 2);
    CHECK(strcmp(tl.e[0].doc_name, "old.md") == 0);
    CHECK(strcmp(tl.e[1].doc_name, "report.md") == 0);

    /* 清洗：'|' ';' → '/' */
    CHECK(np_c4_record(&tl, NULL, "a|b;c", 9, "S", "act|x", 0, NULL, 0, 0));
    CHECK(strcmp(tl.e[0].doc_name, "a/b/c") == 0);
    CHECK(strcmp(tl.e[0].action, "act/x") == 0);

    /* 无文本 → hash16 空（诚实：无指纹） */
    np_c4_timeline_t tl2;
    np_c4_init(&tl2);
    CHECK(np_c4_record(&tl2, NULL, "d", 1, "S", "a", 5, NULL, 0, 0));
    CHECK(tl2.e[0].hash16[0] == '\0');

    /* 参数非法 */
    CHECK(!np_c4_record(NULL, NULL, "d", 1, "S", "a", 0, NULL, 0, 0));
    CHECK(!np_c4_record(&tl2, NULL, "", 1, "S", "a", 0, NULL, 0, 0));
    CHECK(!np_c4_record(&tl2, NULL, "d", 1, "", "a", 0, NULL, 0, 0));
    CHECK(!np_c4_record(&tl2, NULL, NULL, 1, "S", "a", 0, NULL, 0, 0));
    CHECK(tl2.n == 1);                         /* 拒绝后不脏 */

    /* 环形淘汰：>32 条丢最旧（35 条淘汰 3 条，剩 doc3..doc34） */
    np_c4_timeline_t tl3;
    np_c4_init(&tl3);
    char name[32];
    for (int i = 0; i < NP_C4_MAX + 3; i++) {
        snprintf(name, sizeof name, "doc%d", i);
        CHECK(np_c4_record(&tl3, NULL, name, 1, "S", "a", i, NULL, 0, i));
    }
    CHECK(tl3.n == NP_C4_MAX);
    CHECK(strcmp(tl3.e[0].doc_name, "doc34") == 0);          /* 最新 */
    CHECK(strcmp(tl3.e[NP_C4_MAX - 1].doc_name, "doc3") == 0); /* 最旧 */
}

/* ------------------------------------------------- 快照（真文件） -- */
static void test_snapshot(void)
{
    np_c4_timeline_t tl;
    np_c4_init(&tl);
    MKDIR(CKPT_DIR);                           /* 已存在也无害 */

    const char *body = "line one\nline two\ncheck me\n";
    size_t blen = strlen(body);
    CHECK(np_c4_record(&tl, CKPT_DIR, "note.md", 3, "AI", "改写应用",
                       12, body, blen, 5000));
    CHECK(tl.e[0].ckpt[0] != '\0');            /* 快照写成功 */
    CHECK((long)tl.e[0].before_len == (long)blen);

    /* 回读 roundtrip */
    char buf[512];
    size_t got = 0;
    CHECK(np_c4_checkpoint_load(&tl.e[0], CKPT_DIR, buf, sizeof buf, &got));
    CHECK(got == blen);
    CHECK(memcmp(buf, body, blen) == 0);

    /* 超限文本 → 无快照（记录仍成立） */
    {
        static char big[NP_C4_SNAP_MAX + 16];  /* static 避栈溢出 */
        memset(big, 'A', sizeof big);
        CHECK(np_c4_record(&tl, CKPT_DIR, "big.md", 4, "AI", "超限",
                           1, big, sizeof big, 6000));
        CHECK(tl.e[0].ckpt[0] == '\0');        /* has_ckpt=false */
        CHECK(tl.e[0].hash16[0] != '\0');      /* 但指纹仍在 */
    }

    /* fail-closed：文件被删 */
    {
        char p[256];
        snprintf(p, sizeof p, CKPT_DIR "/%s", tl.e[1].ckpt);
        CHECK(remove(p) == 0);
        CHECK(!np_c4_checkpoint_load(&tl.e[1], CKPT_DIR, buf, sizeof buf, &got));
    }
    /* fail-closed：无 ckpt 条目 */
    CHECK(!np_c4_checkpoint_load(&tl.e[0], CKPT_DIR, buf, sizeof buf, &got));
    /* fail-closed：cap 太小 */
    CHECK(np_c4_record(&tl, CKPT_DIR, "note2.md", 3, "AI", "再来一次",
                       13, body, blen, 7000));
    CHECK(!np_c4_checkpoint_load(&tl.e[0], CKPT_DIR, buf, 8, &got));
    /* fail-closed：参数 */
    CHECK(!np_c4_checkpoint_load(NULL, CKPT_DIR, buf, sizeof buf, &got));
    CHECK(!np_c4_checkpoint_load(&tl.e[0], "", buf, sizeof buf, &got));
    CHECK(!np_c4_checkpoint_load(&tl.e[0], CKPT_DIR, NULL, 100, &got));

    /* 清理快照文件 + 目录 */
    for (int i = 0; i < tl.n; i++) {
        char p[256];
        if (tl.e[i].ckpt[0]) {
            snprintf(p, sizeof p, CKPT_DIR "/%s", tl.e[i].ckpt);
            (void)remove(p);
        }
    }
    cleanup_ckpt();
}

/* ------------------------------------------------------------ 搜索 -- */
static void test_search(void)
{
    np_c4_timeline_t tl;
    np_c4_init(&tl);
    np_c4_record(&tl, NULL, "Report.md", 1, "AI", "AI 面板应用（改写）", 1, NULL, 0, 1);
    np_c4_record(&tl, NULL, "notes.txt", 2, "C1", "MD 大纲改写", 2, NULL, 0, 2);
    np_c4_record(&tl, NULL, "main.c", 3, "DIFF", "补丁审查应用", 3, NULL, 0, 3);

    int idx[8];
    CHECK(np_c4_search(&tl, NULL, idx, 8) == 3);          /* 空查询 = 全部 */
    CHECK(np_c4_search(&tl, "", idx, 8) == 3);
    /* "md" 命中 Report.md（doc_name）与 notes.txt（action 含 MD）；
     * newest-first：notes.txt 在索引 1，Report.md 在索引 2 */
    CHECK(np_c4_search(&tl, "md", idx, 8) == 2);
    CHECK(idx[0] == 1 && idx[1] == 2);
    CHECK(np_c4_search(&tl, "REPORT", idx, 8) == 1);
    CHECK(idx[0] == 2);
    CHECK(np_c4_search(&tl, "补丁", idx, 8) == 1);
    CHECK(idx[0] == 0);
    CHECK(np_c4_search(&tl, "不存在", idx, 8) == 0);
    /* cap 截断 */
    CHECK(np_c4_search(&tl, "", idx, 2) == 2);
    /* 参数 */
    CHECK(np_c4_search(NULL, "", idx, 8) == 0);
    CHECK(np_c4_search(&tl, "", NULL, 8) == 0);
    CHECK(np_c4_search(&tl, "", idx, 0) == 0);
}

/* ---------------------------------------------------------- 持久化 -- */
static void test_persist(void)
{
    np_c4_timeline_t tl, tl2;
    np_c4_init(&tl);
    char buf[4096];

    /* 空日志 roundtrip */
    CHECK(np_c4_save(&tl, buf, sizeof buf));
    CHECK(buf[0] == '\0');
    CHECK(np_c4_load(&tl2, ""));
    CHECK(tl2.n == 0);
    CHECK(np_c4_load(&tl2, buf));
    CHECK(tl2.n == 0);

    /* 正常 roundtrip（含快照文件名与 hash） */
    np_c4_record(&tl, NULL, "a.md", 11, "AI", "AI 面板应用", 42,
                 "hello world", 11, 1764400000);
    np_c4_record(&tl, NULL, "b.md", 12, "C1", "大纲改写", 43, NULL, 0, 1764400100);
    /* newest-first：b.md 在 e[0]，a.md 在 e[1] */
    snprintf(tl.e[0].hash16, sizeof tl.e[0].hash16, "0123456789abcdef");
    snprintf(tl.e[0].ckpt, sizeof tl.e[0].ckpt, "c4ck_1_2_0.txt");
    CHECK(np_c4_save(&tl, buf, sizeof buf));
    CHECK(np_c4_load(&tl2, buf));
    CHECK(tl2.n == 2);
    CHECK(tl2.e[0].ts == 1764400100 && tl2.e[0].uid == 12);
    CHECK(strcmp(tl2.e[0].source, "C1") == 0);
    CHECK(strcmp(tl2.e[0].ckpt, "c4ck_1_2_0.txt") == 0);
    CHECK(strcmp(tl2.e[0].hash16, "0123456789abcdef") == 0);
    CHECK(tl2.e[1].rev_before == 42);
    CHECK(strcmp(tl2.e[1].doc_name, "a.md") == 0);

    /* 32 条满 roundtrip */
    np_c4_timeline_t tl3;
    np_c4_init(&tl3);
    char name[32];
    for (int i = 0; i < NP_C4_MAX; i++) {
        snprintf(name, sizeof name, "doc%d", i);
        np_c4_record(&tl3, NULL, name, 1, "S", "a", i, NULL, 0, i);
    }
    CHECK(np_c4_save(&tl3, buf, sizeof buf));
    CHECK(np_c4_load(&tl2, buf));
    CHECK(tl2.n == NP_C4_MAX);

    /* ---- 拒绝路径（整体拒绝，tl 不动） ---- */
    np_c4_timeline_t keep;
    np_c4_init(&keep);
    np_c4_record(&keep, NULL, "keep", 1, "S", "a", 1, NULL, 0, 1);

    CHECK(!np_c4_load(&keep, "1|2|d|S|a|3|4|hash"));          /* 8 段 */
    CHECK(!np_c4_load(&keep, "1|2|d|S|a|3|4|h|x|y"));         /* 10 段 */
    CHECK(!np_c4_load(&keep, "1||d|S|a|3|4|-|"));             /* 空 uid */
    CHECK(!np_c4_load(&keep, "1|2||S|a|3|4|-|"));             /* 空 doc */
    CHECK(!np_c4_load(&keep, "1|2|d||a|3|4|-|"));             /* 空 source */
    CHECK(!np_c4_load(&keep, "x|2|d|S|a|3|4|-|"));            /* ts 非数字 */
    CHECK(!np_c4_load(&keep, "1|y|d|S|a|3|4|-|"));            /* uid 非数字 */
    CHECK(!np_c4_load(&keep, "1|2|d|S|a|z|4|-|"));            /* rev 非数字 */
    CHECK(!np_c4_load(&keep, "1|2|d|S|a|3|q|-|"));            /* len 非数字 */
    CHECK(!np_c4_load(&keep, "1|2|d|S|a|3|-4|-|"));           /* 负 len */
    CHECK(!np_c4_load(&keep, "1|2|d|S|a|3|4|this-hash-is-way-too-long-for-16|"));
                                                              /* hash 超长 */
    CHECK(!np_c4_load(&keep, "1|2|d|S|a|3|4|-|ck;pt"));       /* ckpt 含 ';' */
    {
        char nine[2048];
        int pos = 0;
        for (int i = 0; i < NP_C4_MAX + 1; i++)
            pos += snprintf(nine + pos, sizeof nine - (size_t)pos,
                            "%d|1|d|S|a|%d|4|-|;", i, i);
        nine[pos - 1] = '\0';                                 /* 去尾 ';' */
        CHECK(!np_c4_load(&keep, nine));                      /* 33 条超量 */
    }
    {
        char big[8192];
        memset(big, 'a', sizeof big - 1);
        big[sizeof big - 1] = '\0';
        CHECK(!np_c4_load(&keep, big));                       /* 超长串 */
    }
    CHECK(!np_c4_save(NULL, buf, sizeof buf));
    CHECK(!np_c4_save(&keep, NULL, 10));
    CHECK(!np_c4_load(&keep, NULL));

    /* 拒绝后 keep 不脏 */
    CHECK(keep.n == 1 && strcmp(keep.e[0].doc_name, "keep") == 0);
}

int main(void)
{
    test_record();
    test_snapshot();
    test_search();
    test_persist();
    printf("%d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
