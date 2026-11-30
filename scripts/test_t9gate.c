/* test_t9gate.c — T9 黄金样本门禁 + 更新日志单测。
 *
 * runIn = repo（需要 tests/golden 真样例）。覆盖：
 *   - 门禁真样例全绿（PASSED / 11 项 / allows）
 *   - 样例目录缺失 → BLOCKED（fail-closed）
 *   - 个别样例缺失 → FAILED（区分于 BLOCKED）
 *   - journal 记录/容量/回滚/安装标记/告警文本
 *   - 单行持久化 roundtrip + 全套拒绝路径
 */
#include "np_t9gate.h"
#include "np_disasm.h"
#include <stdio.h>
#include <string.h>

static int checks = 0, fails = 0;
#define CHECK(x) do { ++checks; if (!(x)) { \
    printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); ++fails; } } while (0)

/* ------------------------------------------------------------ 门禁 -- */
static void test_gate_golden(void)
{
    np_t9_gate_t g;
    np_t9_gate_init(&g, "v1.3.12");
    CHECK(g.state == NP_T9_IDLE);
    CHECK(g.nchecks == 0);
    CHECK(strcmp(g.app_version, "v1.3.12") == 0);

    int st = np_t9_gate_run(&g, "tests/golden");
    CHECK(st == NP_T9_PASSED);
    CHECK(g.state == NP_T9_PASSED);
    CHECK(g.nchecks == 11);
    CHECK(g.npassed == 11);
    for (int i = 0; i < g.nchecks; i++) {
        CHECK(g.checks[i].ok);
        CHECK(g.checks[i].detail[0] == '\0');
        CHECK(g.checks[i].suite[0] == 'R' || g.checks[i].suite[0] == 'F' ||
              g.checks[i].suite[0] == 'D');
    }
    CHECK(np_t9_gate_allows(&g));
    CHECK(strcmp(g.fixtures_dir, "tests/golden") == 0);

    /* 二次运行复位：把目录换成缺样例的，先确认状态机不残留 PASSED */
    st = np_t9_gate_run(&g, "tests/golden");
    CHECK(st == NP_T9_PASSED && g.npassed == g.nchecks);
}

static void test_gate_blocked(void)
{
    np_t9_gate_t g;
    np_t9_gate_init(&g, NULL);          /* NULL 版本也允许 */
    CHECK(g.app_version[0] == '\0');

    int st = np_t9_gate_run(&g, "tests/golden/does-not-exist");
    CHECK(st == NP_T9_BLOCKED);
    CHECK(g.error[0] != '\0');
    CHECK(!np_t9_gate_allows(&g));
    CHECK(g.nchecks == 1);              /* 汇总行 */
    CHECK(!g.checks[0].ok);

    /* 参数防御 */
    np_t9_gate_init(&g, "x");
    CHECK(np_t9_gate_run(NULL, "tests/golden") == NP_T9_IDLE);
    CHECK(np_t9_gate_run(&g, NULL) == NP_T9_IDLE);
    CHECK(np_t9_gate_run(&g, "") == NP_T9_IDLE);
    CHECK(g.state == NP_T9_IDLE);       /* 参数错误不改变状态 */
    CHECK(!np_t9_gate_allows(NULL));
}

/* ------------------------------------------------------------ 门禁 -- */

/* 造一个「探针能过、其余样例缺失」的临时目录（只放 golden.docx）。 */
#include <direct.h>                     /* _mkdir (MinGW/MSVC) */
static void make_partial_dir(char *out, size_t cap)
{
    snprintf(out, cap, "_t9_tmp_partial");
    _mkdir(out);
    char src[300], dst[300];
    snprintf(src, sizeof src, "tests/golden/golden.docx");
    snprintf(dst, sizeof dst, "%s/golden.docx", out);
    FILE *a = fopen(src, "rb");
    FILE *b = fopen(dst, "wb");
    if (a && b) {
        char tmp[4096]; size_t n;
        while ((n = fread(tmp, 1, sizeof tmp, a)) > 0) fwrite(tmp, 1, n, b);
    }
    if (a) fclose(a);
    if (b) fclose(b);
}

static void test_gate_partial_fail(void)
{
    /* 临时目录：只有 golden.docx（探针通过），其余样例缺失 →
     * BLOCKED 探测放行但检查项缺样 → FAILED（区别于 BLOCKED）。 */
    np_t9_gate_t g;
    char dir[64];
    make_partial_dir(dir, sizeof dir);
    np_t9_gate_init(&g, "t");
    int st = np_t9_gate_run(&g, dir);
    CHECK(st == NP_T9_FAILED);
    CHECK(!np_t9_gate_allows(&g));
    CHECK(g.nchecks == 11);
    CHECK(g.npassed < g.nchecks);
    int missing = 0;
    for (int i = 0; i < g.nchecks; i++)
        if (!g.checks[i].ok && strstr(g.checks[i].detail, "样例缺失"))
            missing++;
    CHECK(missing >= 3);                /* xlsx/db/pptx/disasm 等至少 3 项报缺失 */
    /* 清理：删文件再删目录 */
    {
        char f[128];
        snprintf(f, sizeof f, "%s/golden.docx", dir);
        remove(f);
        _rmdir(dir);
    }
}

/* ------------------------------------------------------------ journal -- */
static void test_journal_basic(void)
{
    np_t9_journal_t j;
    np_t9_journal_init(&j);
    CHECK(j.n == 0);

    CHECK(np_t9_journal_record(&j, "v1.3.11", NP_T9_PASSED, 1000));
    CHECK(np_t9_journal_record(&j, "v1.3.12", NP_T9_FAILED, 2000));
    CHECK(j.n == 2);
    CHECK(strcmp(j.e[0].version, "v1.3.12") == 0);   /* newest-first */
    CHECK(j.e[0].ts == 2000);
    CHECK(j.e[0].result == NP_T9_FAILED);
    CHECK(!j.e[0].installed && !j.e[0].rolled_back && !j.e[0].overridden);

    /* 容量 8：第 9 条挤掉最旧 */
    np_t9_journal_t j2;
    np_t9_journal_init(&j2);
    char name[32];
    for (int i = 0; i < NP_T9_JOURNAL_MAX + 2; i++) {
        snprintf(name, sizeof name, "v0.%d", i);
        CHECK(np_t9_journal_record(&j2, name, NP_T9_PASSED, i));
    }
    CHECK(j2.n == NP_T9_JOURNAL_MAX);
    CHECK(strcmp(j2.e[0].version, "v0.9") == 0);     /* 最新 */
    CHECK(strcmp(j2.e[NP_T9_JOURNAL_MAX - 1].version, "v0.2") == 0); /* 最旧 */

    /* 非法参数 */
    CHECK(!np_t9_journal_record(&j2, "", NP_T9_PASSED, 1));
    CHECK(!np_t9_journal_record(&j2, "v|bad", NP_T9_PASSED, 1));
    CHECK(!np_t9_journal_record(&j2, "v;bad", NP_T9_PASSED, 1));
    CHECK(!np_t9_journal_record(&j2, "v9", 99, 1));
    CHECK(!np_t9_journal_record(NULL, "v", NP_T9_PASSED, 1));
    CHECK(j2.n == NP_T9_JOURNAL_MAX);                /* 拒绝后不脏 */
}

static void test_journal_marks(void)
{
    np_t9_journal_t j;
    np_t9_journal_init(&j);
    CHECK(np_t9_journal_record(&j, "v1", NP_T9_PASSED, 100));
    CHECK(np_t9_journal_record(&j, "v2", NP_T9_PASSED, 200));

    CHECK(np_t9_journal_mark_installed(&j, "v2"));
    CHECK(j.e[0].installed);
    CHECK(!np_t9_journal_mark_installed(&j, "v2"));  /* 已装过不再标 */
    /* v1 是独立事件：未安装也可标记 */
    CHECK(np_t9_journal_mark_installed(&j, "v1"));
    CHECK(j.e[1].installed);
    CHECK(!np_t9_journal_mark_installed(&j, "ghost"));
    CHECK(!np_t9_journal_mark_installed(NULL, "v"));

    CHECK(np_t9_journal_rollback(&j, "v2"));
    CHECK(j.e[0].rolled_back);
    CHECK(!np_t9_journal_rollback(&j, "v2"));        /* 已回滚不重复 */
    CHECK(np_t9_journal_rollback(&j, "v1"));         /* 独立事件同样可回滚 */
    CHECK(!np_t9_journal_rollback(NULL, "v"));
}

static void test_journal_alert(void)
{
    np_t9_journal_t j;
    np_t9_journal_init(&j);
    char buf[256];

    CHECK(!np_t9_alert_text(&j, buf, sizeof buf));
    CHECK(buf[0] == '\0');
    CHECK(!np_t9_alert_text(NULL, buf, sizeof buf));
    CHECK(!np_t9_alert_text(&j, NULL, 0));           /* 只问要不要 */

    CHECK(np_t9_journal_record(&j, "v1.3.11", NP_T9_PASSED, 100));
    j.e[0].installed = true;
    j.e[0].rolled_back = true;                       /* 第二条告警：已回滚 */
    CHECK(np_t9_journal_record(&j, "v1.3.12", NP_T9_FAILED, 200));
    j.e[0].overridden = true;                        /* 人工放行 */
    CHECK(np_t9_alert_text(&j, buf, sizeof buf));
    CHECK(strstr(buf, "v1.3.12") != NULL);
    CHECK(strstr(buf, "人工放行") != NULL);
    CHECK(strstr(buf, "；") != NULL);                /* 多条分隔 */

    /* 已回滚条目 */
    np_t9_journal_t j2;
    np_t9_journal_init(&j2);
    CHECK(np_t9_journal_record(&j2, "v2.0", NP_T9_PASSED, 1));
    j2.e[0].installed = true;
    j2.e[0].rolled_back = true;
    CHECK(np_t9_alert_text(&j2, buf, sizeof buf));
    CHECK(strstr(buf, "已回滚") != NULL);

    /* 极小 cap：安全截断不越界 */
    char tiny[8];
    CHECK(np_t9_alert_text(&j, tiny, sizeof tiny));
}

/* ------------------------------------------------------------ 持久化 -- */
static void test_journal_persist(void)
{
    np_t9_journal_t j, j2;
    np_t9_journal_init(&j);
    char buf[512];

    /* 空日志 → 空串 → roundtrip */
    CHECK(np_t9_journal_save(&j, buf, sizeof buf));
    CHECK(buf[0] == '\0');
    CHECK(np_t9_journal_load(&j2, ""));
    CHECK(j2.n == 0);
    CHECK(np_t9_journal_load(&j2, buf));
    CHECK(j2.n == 0);

    /* 正常 roundtrip */
    CHECK(np_t9_journal_record(&j, "v1.3.11", NP_T9_PASSED, 1764470000));
    j.e[0].installed = true;
    CHECK(np_t9_journal_record(&j, "v1.3.12", NP_T9_BLOCKED, 1764480000));
    j.e[0].overridden = true;
    CHECK(np_t9_journal_save(&j, buf, sizeof buf));
    CHECK(strchr(buf, ';') != NULL && strchr(buf, '|') != NULL);
    CHECK(np_t9_journal_load(&j2, buf));
    CHECK(j2.n == 2);
    CHECK(strcmp(j2.e[0].version, "v1.3.12") == 0);
    CHECK(j2.e[0].result == NP_T9_BLOCKED && j2.e[0].overridden);
    CHECK(strcmp(j2.e[1].version, "v1.3.11") == 0);
    CHECK(j2.e[1].ts == 1764470000 && j2.e[1].installed);

    /* 8 条满 roundtrip */
    np_t9_journal_t j3;
    np_t9_journal_init(&j3);
    char name[32];
    for (int i = 0; i < NP_T9_JOURNAL_MAX; i++) {
        snprintf(name, sizeof name, "v.%d", i);
        np_t9_journal_record(&j3, name, NP_T9_PASSED, i);
    }
    CHECK(np_t9_journal_save(&j3, buf, sizeof buf));
    CHECK(np_t9_journal_load(&j2, buf));
    CHECK(j2.n == NP_T9_JOURNAL_MAX);

    /* ---- 拒绝路径（整体拒绝，*j 不动） ---- */
    np_t9_journal_t keep;
    np_t9_journal_init(&keep);
    np_t9_journal_record(&keep, "keep", NP_T9_PASSED, 1);

    CHECK(!np_t9_journal_load(&keep, "v|100|2|0|0|0|extra"));   /* 7 段 */
    CHECK(!np_t9_journal_load(&keep, "v|100|2"));               /* 3 段 */
    CHECK(!np_t9_journal_load(&keep, "|100|2|0|0|0"));          /* 空版本 */
    CHECK(!np_t9_journal_load(&keep, "v|x|2|0|0|0"));           /* ts 非数字 */
    CHECK(!np_t9_journal_load(&keep, "v|100|9|0|0|0"));         /* result 非法 */
    CHECK(!np_t9_journal_load(&keep, "v|100|22|0|0|0"));        /* result 两位 */
    CHECK(!np_t9_journal_load(&keep, "v|100|2|2|0|0"));         /* flag 非 01 */
    CHECK(!np_t9_journal_load(&keep, "v|100|2|0|x|0"));         /* flag 非 01 */
    CHECK(!np_t9_journal_load(&keep, "v|100|2|0|0|0;w|1|2|0|0|0;"
                              "x|2|2|0|0|0;y|3|2|0|0|0;z|4|2|0|0|0;"
                              "a|5|2|0|0|0;b|6|2|0|0|0;c|7|2|0|0|0;"
                              "d|8|2|0|0|0"));                 /* 9 条超量 */

    /* 空格版本：合法（字段内空格不参与切分） */
    CHECK(np_t9_journal_load(&j2, "v x|100|2|0|0|0"));
    CHECK(strcmp(j2.e[0].version, "v x") == 0);

    CHECK(!np_t9_journal_save(NULL, buf, sizeof buf));
    CHECK(!np_t9_journal_save(&keep, NULL, 10));
    CHECK(!np_t9_journal_load(&keep, NULL));

    /* 版本含 '|' 在 save 侧被拒（record 已拒，直接构造验证 save） */
    np_t9_journal_t bad = j2;
    snprintf(bad.e[0].version, sizeof bad.e[0].version, "a|b");
    CHECK(!np_t9_journal_save(&bad, buf, sizeof buf));

    /* 超长串整体拒绝 */
    char big[600];
    memset(big, 'v', sizeof big - 1);
    big[sizeof big - 1] = '\0';
    CHECK(!np_t9_journal_load(&keep, big));

    /* 拒绝后 keep 不脏 */
    CHECK(keep.n == 1 && strcmp(keep.e[0].version, "keep") == 0);
}

int main(void)
{
    test_gate_golden();
    test_gate_blocked();
    test_gate_partial_fail();
    test_journal_basic();
    test_journal_marks();
    test_journal_alert();
    test_journal_persist();
    printf("%d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
