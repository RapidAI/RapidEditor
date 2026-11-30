/* test_collab.c — D3 协作评审单测。
 * 覆盖：新增校验（参数/字节区间/行区间/满员 fail-closed）/清洗/指纹/
 * 摘录截断/锚校验三态（FRESH/DRIFTED/STALE）/状态流转/删除/搜索（大小写
 * 不敏感）/统计/持久化 roundtrip + next_id 恢复 + 损坏输入整体拒绝。
 * 纯内存操作，runIn = repo。
 */
#include "np_collab.h"
#include <stdio.h>
#include <string.h>

static int checks = 0, fails = 0;
#define CHECK(x) do { ++checks; if (!(x)) { \
    printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); ++fails; } } while (0)

/* ------------------------------------------------------------ 新增 -- */
static void test_add(void)
{
    np_collab_list_t rl;
    np_collab_init(&rl);
    CHECK(rl.n == 0 && rl.next_id == 0);

    const char *doc = "alpha\nbeta\ngamma\ndelta\n";
    size_t dn = strlen(doc);                    /* 4 行 */
    long id = -1;

    /* 基本新增：全选第一行 "alpha"（字节 [0,6)） */
    CHECK(np_collab_add(&rl, "alice", "doc.md", 7, 42, doc, dn,
                        1, 1, 0, 5, "首行措辞需要改", 1000, &id));
    CHECK(rl.n == 1 && id == 0 && rl.next_id == 1);
    CHECK(rl.t[0].uid == 7 && rl.t[0].rev == 42 && rl.t[0].len == (long)dn);
    CHECK(rl.t[0].status == NP_COLLAB_OPEN && rl.t[0].ts == 1000);
    CHECK(rl.t[0].ts_resolved == 0);
    CHECK(rl.t[0].line_start == 1 && rl.t[0].line_end == 1);
    CHECK(rl.t[0].byte_start == 0 && rl.t[0].byte_end == 5);
    CHECK(strcmp(rl.t[0].quoted, "alpha") == 0);
    CHECK(strlen(rl.t[0].hash16) == 16);
    /* SHA-256("alpha\nbeta\ngamma\ndelta\n") 前 8 字节手算对齐：
     * 用已知向量验证——SHA-256("abc") = ba7816bf8f01cfea414140de5dae2223 */
    {
        np_collab_list_t r2;
        np_collab_init(&r2);
        CHECK(np_collab_add(&r2, "a", "d", 1, 0, "abc", 3, 1, 1, 0, 0,
                            "x", 0, NULL));
        CHECK(strcmp(r2.t[0].hash16, "ba7816bf8f01cfea") == 0);
    }

    /* newest-first：后加的在前 */
    long id2 = -1;
    CHECK(np_collab_add(&rl, "bob", "doc.md", 7, 43, doc, dn,
                        3, 3, 11, 16, "gamma 也有问题", 1001, &id2));
    CHECK(rl.n == 2 && id2 == 1);
    CHECK(strcmp(rl.t[0].author, "bob") == 0);
    CHECK(strcmp(rl.t[1].author, "alice") == 0);
    CHECK(strcmp(rl.t[0].quoted, "gamma") == 0);

    /* 参数非法 fail-closed */
    CHECK(!np_collab_add(NULL, "a", "d", 0, 0, doc, dn, 1, 1, 0, 1, "b", 0, NULL));
    CHECK(!np_collab_add(&rl, "", "d", 0, 0, doc, dn, 1, 1, 0, 1, "b", 0, NULL));
    CHECK(!np_collab_add(&rl, "a", "", 0, 0, doc, dn, 1, 1, 0, 1, "b", 0, NULL));
    CHECK(!np_collab_add(&rl, "a", "d", 0, 0, doc, dn, 1, 1, 0, 1, "", 0, NULL));
    CHECK(!np_collab_add(&rl, "a", "d", 0, 0, NULL, 0, 1, 1, 0, 1, "b", 0, NULL));
    CHECK(!np_collab_add(&rl, "a", "d", 0, 0, doc, 0, 1, 1, 0, 1, "b", 0, NULL));

    /* 字节区间越界 fail-closed */
    CHECK(!np_collab_add(&rl, "a", "d", 0, 0, doc, dn, 1, 1, -1, 3, "b", 0, NULL));
    CHECK(!np_collab_add(&rl, "a", "d", 0, 0, doc, dn, 1, 1, 5, 3, "b", 0, NULL));
    CHECK(!np_collab_add(&rl, "a", "d", 0, 0, doc, dn, 1, 1, 0, (long)dn + 1, "b", 0, NULL));

    /* 行区间非法 fail-closed（含总行数上界） */
    CHECK(!np_collab_add(&rl, "a", "d", 0, 0, doc, dn, 0, 1, 0, 1, "b", 0, NULL));
    CHECK(!np_collab_add(&rl, "a", "d", 0, 0, doc, dn, 2, 1, 0, 1, "b", 0, NULL));
    CHECK(!np_collab_add(&rl, "a", "d", 0, 0, doc, dn, 1, 5, 0, 1, "b", 0, NULL));
    /* 总行数边界：4 行文本，line_end=4 合法、5 非法 */
    CHECK(np_collab_add(&rl, "a", "d", 0, 0, doc, dn, 4, 4, (long)dn - 1, (long)dn, "b", 0, NULL));
    CHECK(!np_collab_add(&rl, "a", "d", 0, 0, doc, dn, 1, 5, 0, 1, "b", 0, NULL));

    /* 空 doc（0 行）拒绝 */
    CHECK(!np_collab_add(&rl, "a", "d", 0, 0, "", 0, 1, 1, 0, 0, "b", 0, NULL));

    /* 清洗：'|' ';' → '/'、\r \n → ' '、超长截断 */
    {
        np_collab_list_t r3;
        np_collab_init(&r3);
        CHECK(np_collab_add(&r3, "a|b;c", "d|x", 0, 0, doc, dn, 1, 1, 0, 5,
                            "body|with;pipes\nand\rmultiline", 0, NULL));
        CHECK(strcmp(r3.t[0].author, "a/b/c") == 0);
        CHECK(strcmp(r3.t[0].doc_name, "d/x") == 0);
        CHECK(strcmp(r3.t[0].body, "body/with/pipes and multiline") == 0);
        /* 摘录截断：选区跨 6 字节 "alpha"，quoted 容量 96 → 原样 */
        CHECK(strcmp(r3.t[0].quoted, "alpha") == 0);
    }
    /* 摘录截断到 cap-1 */
    {
        np_collab_list_t r4;
        np_collab_init(&r4);
        char big[4096];
        for (int i = 0; i < 4095; i++) big[i] = (char)('a' + i % 26);
        big[4095] = '\0';
        CHECK(np_collab_add(&r4, "a", "d", 0, 0, big, 4095, 1, 1, 0, 4095,
                            "b", 0, NULL));
        CHECK(strlen(r4.t[0].quoted) == NP_COLLAB_QUOTE_CAP - 1);
        CHECK(r4.t[0].quoted[0] == 'a');
    }

    /* 满员拒绝（不挤旧评审），删除腾位后可再增 */
    {
        np_collab_list_t r5;
        np_collab_init(&r5);
        for (int i = 0; i < NP_COLLAB_MAX; i++) {
            char body[32];
            snprintf(body, sizeof body, "c%d", i);
            CHECK(np_collab_add(&r5, "a", "d", 0, 0, doc, dn, 1, 1, 0, 5,
                                body, i, NULL));
        }
        CHECK(r5.n == NP_COLLAB_MAX);
        CHECK(!np_collab_add(&r5, "a", "d", 0, 0, doc, dn, 1, 1, 0, 5,
                             "overflow", 999, NULL));
        CHECK(r5.n == NP_COLLAB_MAX);
        /* t[0] 是最新的（id=31），t[31] 是最早的（id=0） */
        CHECK(r5.t[0].id == NP_COLLAB_MAX - 1 && r5.t[31].id == 0);
        CHECK(np_collab_delete(&r5, 0));
        CHECK(r5.n == NP_COLLAB_MAX - 1);
        CHECK(np_collab_add(&r5, "a", "d", 0, 0, doc, dn, 1, 1, 0, 5,
                            "fits-now", 999, NULL));
        CHECK(r5.n == NP_COLLAB_MAX && r5.t[0].id == NP_COLLAB_MAX);
    }
}

/* ------------------------------------------------- 状态流转 / 删除 -- */
static void test_flow(void)
{
    np_collab_list_t rl;
    np_collab_init(&rl);
    const char *doc = "one\ntwo\n";
    long id1 = -1, id2 = -1;
    CHECK(np_collab_add(&rl, "a", "d", 0, 0, doc, strlen(doc), 1, 1, 0, 3,
                        "b1", 100, &id1));
    CHECK(np_collab_add(&rl, "b", "d", 0, 0, doc, strlen(doc), 2, 2, 4, 7,
                        "b2", 101, &id2));
    CHECK(id1 == 0 && id2 == 1);

    /* 未知 id 一律 false */
    CHECK(!np_collab_resolve(&rl, 99, 0));
    CHECK(!np_collab_reopen(&rl, 99));
    CHECK(!np_collab_delete(&rl, 99));
    CHECK(!np_collab_resolve(NULL, 0, 0));

    /* 解决：记时刻 */
    CHECK(np_collab_resolve(&rl, id1, 555));
    CHECK(rl.t[1].status == NP_COLLAB_RESOLVED && rl.t[1].ts_resolved == 555);
    /* 重开：时刻归零 */
    CHECK(np_collab_reopen(&rl, id1));
    CHECK(rl.t[1].status == NP_COLLAB_OPEN && rl.t[1].ts_resolved == 0);
    CHECK(np_collab_resolve(&rl, id1, 556));

    /* 删除：中间删除后其余前移、顺序保持 newest-first */
    CHECK(np_collab_delete(&rl, id1));
    CHECK(rl.n == 1 && rl.t[0].id == id2);
    CHECK(np_collab_delete(&rl, id2));
    CHECK(rl.n == 0);
    CHECK(np_collab_delete(&rl, id2) == false);
}

/* ------------------------------------------------------- 锚校验 -- */
static void test_anchor(void)
{
    np_collab_list_t rl;
    np_collab_init(&rl);
    const char *doc = "alpha\nbeta\ngamma\ndelta\n";
    size_t dn = strlen(doc);
    CHECK(np_collab_add(&rl, "a", "d", 0, 0, doc, dn, 1, 1, 0, 5,
                        "b", 0, NULL));
    const np_collab_t *t = &rl.t[0];

    /* FRESH：文档未变 */
    CHECK(np_collab_anchor_check(t, doc, dn) == NP_COLLAB_FRESH);

    /* DRIFTED：文档已改，但字节区间内容仍是 "alpha" */
    const char *doc2 = "alpha\nBETA\ngamma\ndelta\n";
    CHECK(np_collab_anchor_check(t, doc2, strlen(doc2)) == NP_COLLAB_DRIFTED);
    /* 区间内容挪了位置也不算 DRIFTED（只按记录的字节偏移核对） */
    const char *doc3 = "xx\nalpha\nbeta\ngamma\ndelta\n";
    CHECK(np_collab_anchor_check(t, doc3, strlen(doc3)) == NP_COLLAB_STALE);

    /* STALE：区间内容被改（改动落在摘录前缀内） */
    const char *doc4 = "XLpha\nbeta\ngamma\ndelta\n";
    CHECK(np_collab_anchor_check(t, doc4, strlen(doc4)) == NP_COLLAB_STALE);
    /* STALE：文本缩短到区间放不下 */
    CHECK(np_collab_anchor_check(t, "al", 2) == NP_COLLAB_STALE);
    /* STALE：空文本 */
    CHECK(np_collab_anchor_check(t, "", 0) == NP_COLLAB_STALE);
    /* STALE：参数非法 */
    CHECK(np_collab_anchor_check(NULL, doc, dn) == NP_COLLAB_STALE);
    CHECK(np_collab_anchor_check(t, NULL, dn) == NP_COLLAB_STALE);

    /* 空摘录（空选区）+ 指纹不符 → STALE（无法复核） */
    {
        np_collab_list_t r2;
        np_collab_init(&r2);
        CHECK(np_collab_add(&r2, "a", "d", 0, 0, doc, dn, 1, 1, 3, 3,
                            "empty-sel", 0, NULL));
        CHECK(r2.t[0].quoted[0] == '\0');
        CHECK(np_collab_anchor_check(&r2.t[0], doc, dn) == NP_COLLAB_FRESH);
        CHECK(np_collab_anchor_check(&r2.t[0], doc2, strlen(doc2)) ==
              NP_COLLAB_STALE);
    }
    /* 长选区截断摘录仍可 DRIFTED：摘录是区间前缀，memcmp 前缀一致即可 */
    {
        np_collab_list_t r3;
        np_collab_init(&r3);
        char big[4096];
        for (int i = 0; i < 4095; i++) big[i] = (char)('a' + i % 26);
        big[4095] = '\0';
        CHECK(np_collab_add(&r3, "a", "d", 0, 0, big, 4095, 1, 1, 0, 4095,
                            "whole-doc", 0, NULL));
        CHECK(strlen(r3.t[0].quoted) == NP_COLLAB_QUOTE_CAP - 1);
        CHECK(np_collab_anchor_check(&r3.t[0], big, 4095) == NP_COLLAB_FRESH);
        /* 前 95 字节（摘录前缀）不变、之后改动 → DRIFTED */
        char big2[4096];
        memcpy(big2, big, 4096);
        big2[200] = '#';
        CHECK(np_collab_anchor_check(&r3.t[0], big2, 4095) ==
              NP_COLLAB_DRIFTED);
        /* 摘录前缀内改动 → STALE */
        char big3[4096];
        memcpy(big3, big, 4096);
        big3[0] = '#';
        CHECK(np_collab_anchor_check(&r3.t[0], big3, 4095) ==
              NP_COLLAB_STALE);
    }
}

/* ------------------------------------------------- 搜索 / 统计 -- */
static void test_search_counts(void)
{
    np_collab_list_t rl;
    np_collab_init(&rl);
    const char *doc = "one\ntwo\n";
    CHECK(np_collab_add(&rl, "alice", "report.md", 0, 0, doc, 7, 1, 1, 0, 3,
                        "关于 API 超时", 0, NULL));
    CHECK(np_collab_add(&rl, "Bob", "notes.txt", 0, 0, doc, 7, 2, 2, 4, 7,
                        "typo here", 0, NULL));
    CHECK(np_collab_add(&rl, "carol", "report.md", 0, 0, doc, 7, 1, 2, 0, 7,
                        "ALICE 的相关补充", 0, NULL));
    CHECK(np_collab_resolve(&rl, 2, 0));

    int idx[NP_COLLAB_MAX];
    CHECK(np_collab_search(&rl, "alice", idx, NP_COLLAB_MAX) == 2);
    CHECK(np_collab_search(&rl, "ALICE", idx, NP_COLLAB_MAX) == 2);
    CHECK(np_collab_search(&rl, "report", idx, NP_COLLAB_MAX) == 2);
    CHECK(np_collab_search(&rl, "typo", idx, NP_COLLAB_MAX) == 1 &&
          rl.t[idx[0]].id == 1);
    CHECK(np_collab_search(&rl, "", idx, NP_COLLAB_MAX) == 3);
    CHECK(np_collab_search(&rl, NULL, idx, NP_COLLAB_MAX) == 3);
    CHECK(np_collab_search(&rl, "nomatch", idx, NP_COLLAB_MAX) == 0);
    /* cap 截断 */
    CHECK(np_collab_search(&rl, "", idx, 2) == 2);
    /* 参数非法 */
    CHECK(np_collab_search(NULL, "", idx, 4) == 0);
    CHECK(np_collab_search(&rl, "", NULL, 4) == 0);

    int o = -1, r = -1;
    np_collab_counts(&rl, &o, &r);
    CHECK(o == 2 && r == 1);
    np_collab_counts(&rl, NULL, &r);
    CHECK(r == 1);
    np_collab_counts(NULL, &o, NULL);
    CHECK(o == 0);
}

/* ------------------------------------------------------- 持久化 -- */
static void test_save_load(void)
{
    np_collab_list_t rl;
    np_collab_init(&rl);
    const char *doc = "alpha\nbeta\ngamma\ndelta\n";
    CHECK(np_collab_add(&rl, "alice", "doc.md", 7, 42, doc, strlen(doc),
                        1, 2, 0, 12, "前两行要改", 1000, NULL));
    CHECK(np_collab_add(&rl, "bob", "other.c", 9, 7, doc, strlen(doc),
                        3, 3, 11, 16, "gamma 也有问题", 1001, NULL));
    CHECK(np_collab_resolve(&rl, 0, 1234));

    char buf[NP_COLLAB_SAVE_CAP];
    CHECK(np_collab_save(&rl, buf, sizeof buf));
    CHECK(strchr(buf, ';') != NULL);           /* 两条 → 有分条符 */
    CHECK(!strstr(buf, "\n"));                 /* 单行 */

    /* roundtrip */
    np_collab_list_t r2;
    CHECK(np_collab_load(&r2, buf));
    CHECK(r2.n == 2 && r2.next_id == 2);
    CHECK(strcmp(r2.t[0].author, "bob") == 0);
    CHECK(strcmp(r2.t[1].author, "alice") == 0);
    CHECK(r2.t[1].status == NP_COLLAB_RESOLVED && r2.t[1].ts_resolved == 1234);
    CHECK(r2.t[0].uid == 9 && r2.t[0].rev == 7);
    CHECK(r2.t[0].line_start == 3 && r2.t[0].byte_end == 16);
    CHECK(strcmp(r2.t[1].hash16, rl.t[1].hash16) == 0);
    CHECK(strcmp(r2.t[1].quoted, "alpha beta g") == 0);

    /* next_id 恢复：load 后新增 id 续接 */
    long nid = -1;
    CHECK(np_collab_add(&r2, "c", "d", 0, 0, doc, strlen(doc), 1, 1, 0, 1,
                        "b", 0, &nid));
    CHECK(nid == 2 && r2.next_id == 3);

    /* 空串 = 空列表；空列表保存为空串 */
    np_collab_list_t r3;
    CHECK(np_collab_load(&r3, ""));
    CHECK(r3.n == 0);
    char ebuf[64];
    np_collab_list_t r0;
    np_collab_init(&r0);
    CHECK(np_collab_save(&r0, ebuf, sizeof ebuf) && ebuf[0] == '\0');
    CHECK(np_collab_load(&r3, ebuf) && r3.n == 0);

    /* 损坏输入整体拒绝 */
    np_collab_list_t r4;
    CHECK(!np_collab_load(&r4, NULL));
    CHECK(!np_collab_load(NULL, buf));
    CHECK(!np_collab_load(&r4, "1|2|0|0|0|d|a|0|1|x|1|1|0|1|q"));       /* 15 段 */
    CHECK(!np_collab_load(&r4, "1|2|0|0|0|d|a|0|1|x|1|1|0|1|q|b|extra"));/* 17 段 */
    CHECK(!np_collab_load(&r4, "x|2|0|0|0|d|a|0|1|-|1|1|0|1|q|b"));     /* id 非数字 */
    CHECK(!np_collab_load(&r4, "1|2|0|9|0|d|a|0|1|-|1|1|0|1|q|b"));     /* 未知状态 */
    CHECK(!np_collab_load(&r4, "1|2|0|0|0||a|0|1|-|1|1|0|1|q|b"));      /* doc 空 */
    CHECK(!np_collab_load(&r4, "1|2|0|0|0|d||0|1|-|1|1|0|1|q|b"));      /* author 空 */
    CHECK(!np_collab_load(&r4, "1|2|0|0|0|d|a|0|1|-|0|1|0|1|q|b"));     /* ls<1 */
    CHECK(!np_collab_load(&r4, "1|2|0|0|0|d|a|0|1|-|2|1|0|1|q|b"));     /* le<ls */
    CHECK(!np_collab_load(&r4, "1|2|0|0|0|d|a|0|1|-|1|1|5|3|q|b"));     /* be<bs */
    CHECK(!np_collab_load(&r4, "1|2|0|0|0|d|a|0|1|-|1|1|0|1|q|"));      /* body 空 */
    CHECK(!np_collab_load(&r4, "1|-2|0|0|0|d|a|0|1|-|1|1|0|1|q|b"));    /* ts 负数 */
    CHECK(!np_collab_load(&r4, "-1|2|0|0|0|d|a|0|1|-|1|1|0|1|q|b"));    /* id 负数 */

    /* hash "-" → 空 hash 合法且 roundtrip */
    np_collab_list_t r5;
    CHECK(np_collab_load(&r5, "1|2|0|1|0|d|a|0|1|-|1|1|0|1|q|b"));
    CHECK(r5.n == 1 && r5.t[0].hash16[0] == '\0');
    CHECK(r5.t[0].status == NP_COLLAB_RESOLVED);
    CHECK(strcmp(np_collab_status_name(r5.t[0].status), "已解决") == 0);
    CHECK(strcmp(np_collab_status_name(NP_COLLAB_OPEN), "待处理") == 0);
    CHECK(strcmp(np_collab_verdict_name(NP_COLLAB_FRESH),
                 "指纹吻合（文档未变）") == 0);
    CHECK(strcmp(np_collab_verdict_name(NP_COLLAB_DRIFTED),
                 "文档已改（摘录仍可定位）") == 0);
    CHECK(strcmp(np_collab_verdict_name(NP_COLLAB_STALE),
                 "无法定位（已失效）") == 0);
    CHECK(strcmp(np_collab_status_name(99), "未知") == 0);

    /* 超量整体拒绝：33 条 */
    {
        char big[NP_COLLAB_SAVE_CAP];
        size_t pos = 0;
        big[0] = '\0';
        for (int i = 0; i < NP_COLLAB_MAX + 1; i++) {
            char seg[128];
            int w = snprintf(seg, sizeof seg,
                             "%d|0|0|0|0|d|a|0|1|-|1|1|0|1|q|b%d", i, i);
            if (pos) big[pos++] = ';';
            memcpy(big + pos, seg, (size_t)w + 1);
            pos += (size_t)w;
        }
        np_collab_list_t r6;
        CHECK(!np_collab_load(&r6, big));      /* 33 > 32 → 整体拒绝 */
    }
}

int main(void)
{
    test_add();
    test_flow();
    test_anchor();
    test_search_counts();
    test_save_load();
    printf("collab: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
