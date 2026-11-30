/* test_f5path.c — F5 格式路径语法与证据回跳单测。
 * 覆盖：三种语法解析与规范化/XML 严格父子层级定位（同名兄弟/自闭合/
 * 注释跳过）/sheet!cell 与 table.col.row 单元格定位/B5 Citation 对接/
 * 本地读回 CRC32 与哈希失配拒绝/越界与损坏输入 fail-closed 不触输出。
 */
#include "np_f5path.h"
#include <stdio.h>
#include <string.h>

static int checks = 0, fails = 0;
#define CHECK(x) do { ++checks; if (!(x)) { \
    printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); ++fails; } } while (0)

static const char XML[] =
    "<w:document><w:body>"
    "<w:tbl/><w:tbl><w:tr>alpha</w:tr><w:tr>beta</w:tr></w:tbl>"
    "</w:body></w:document>";
static const char P_TR[] =
    "/word/document.xml#/w:document[0]/w:body[0]/w:tbl[1]/w:tr[0]";
static const char P_TBL0[] =
    "/word/document.xml#/w:document[0]/w:body[0]/w:tbl[0]";
static const char CSV[] = "A,B,C\nD,E,F\nG,H,I\n";
static const char BLOCKS[] = "a,b,c\n1,2,3\n\nX,Y,Z\n7,8,9\n";

/* ------------------------------------------------- 语法解析 -- */
static void test_parse_xml(void)
{
    np_f5_path_t p;
    char canon[NP_F5_PATH_CAP];
    CHECK(np_f5_parse(P_TR, &p));
    CHECK(p.kind == NP_F5_XML);
    CHECK(strcmp(p.part, "/word/document.xml") == 0);
    CHECK(p.ntags == 4);
    CHECK(strcmp(p.tags[0], "w:document") == 0 && p.idx[0] == 0);
    CHECK(strcmp(p.tags[2], "w:tbl") == 0 && p.idx[2] == 1);
    CHECK(np_f5_format(&p, canon, sizeof canon));
    CHECK(strcmp(canon, P_TR) == 0);

    /* 省略 [0] 也合法，规范化时补齐 */
    CHECK(np_f5_parse("word/document.xml#/w:document/w:body/w:tbl[2]", &p));
    CHECK(p.idx[0] == 0 && p.idx[1] == 0 && p.idx[2] == 2);
    CHECK(np_f5_format(&p, canon, sizeof canon));
    CHECK(strcmp(canon, "word/document.xml#/w:document[0]/w:body[0]/w:tbl[2]") == 0);

    CHECK(!np_f5_parse("word/document.xml", &p));       /* 无 # */
    CHECK(!np_f5_parse("#/w:doc[0]", &p));               /* 空 part */
    CHECK(!np_f5_parse("word doc.xml#/w:doc[0]", &p));   /* part 含空格 */
    CHECK(!np_f5_parse("word/document.xml#w:doc[0]", &p)); /* 无前导 / */
    CHECK(!np_f5_parse("word/document.xml#/w:doc[0]//w:p[0]", &p));
    CHECK(!np_f5_parse("word/document.xml#/9bad[0]", &p));
    CHECK(!np_f5_parse("word/document.xml#/w:doc[-1]", &p));
    CHECK(!np_f5_parse("word/document.xml#/w:doc[1x]", &p));
    CHECK(!np_f5_parse("word/document.xml#/w:doc[0]trail", &p));
    CHECK(!np_f5_parse("word/document.xml#/", &p));
    CHECK(!np_f5_parse(NULL, &p));
    CHECK(!np_f5_parse(P_TR, NULL));
}

static void test_parse_sheet(void)
{
    np_f5_path_t p;
    char canon[NP_F5_PATH_CAP];
    CHECK(np_f5_parse("Sheet1!B3", &p));
    CHECK(p.kind == NP_F5_SHEET);
    CHECK(strcmp(p.sheet, "Sheet1") == 0);
    CHECK(p.cell_col == 2 && p.cell_row == 3);
    CHECK(np_f5_format(&p, canon, sizeof canon));
    CHECK(strcmp(canon, "Sheet1!B3") == 0);

    CHECK(np_f5_parse("'My Sheet'!XFD1048576", &p));
    CHECK(strcmp(p.sheet, "My Sheet") == 0);
    CHECK(p.cell_col == 16384 && p.cell_row == 1048576);
    CHECK(np_f5_format(&p, canon, sizeof canon));
    CHECK(strcmp(canon, "'My Sheet'!XFD1048576") == 0);

    CHECK(np_f5_parse("A!A1", &p));
    CHECK(p.cell_col == 1 && p.cell_row == 1);
    CHECK(!np_f5_parse("!A1", &p));
    CHECK(!np_f5_parse("Sheet1!", &p));
    CHECK(!np_f5_parse("Sheet1!1A", &p));
    CHECK(!np_f5_parse("Sheet1!XFE1", &p));
    CHECK(!np_f5_parse("Sheet1!A1048577", &p));
    CHECK(!np_f5_parse("Sheet1!A0", &p));
    CHECK(!np_f5_parse("Sh[e]et!A1", &p));
    CHECK(!np_f5_parse("Sheet One!A1", &p));           /* 空格须引号 */
    CHECK(!np_f5_parse("'Sheet1!A1", &p));
    CHECK(!np_f5_parse("Sheet1!ABCD1", &p));
    CHECK(np_f5_kind_name(p.kind) != NULL);             /* 非空字符串 */
}

static void test_parse_table(void)
{
    np_f5_path_t p;
    char canon[NP_F5_PATH_CAP];
    CHECK(np_f5_parse("12.3.4", &p));
    CHECK(p.kind == NP_F5_TABLE);
    CHECK(p.table == 12 && p.col == 3 && p.row == 4);
    CHECK(np_f5_format(&p, canon, sizeof canon));
    CHECK(strcmp(canon, "12.3.4") == 0);

    CHECK(np_f5_parse("DB.TABLE.7.COL.2.ROW.9", &p));
    CHECK(p.table == 7 && p.col == 2 && p.row == 9);
    CHECK(np_f5_format(&p, canon, sizeof canon));
    CHECK(strcmp(canon, "7.2.9") == 0);

    CHECK(!np_f5_parse("1.2", &p));
    CHECK(!np_f5_parse("1.2.3.4", &p));
    CHECK(!np_f5_parse("0.2.3", &p));
    CHECK(!np_f5_parse("1.0.3", &p));
    CHECK(!np_f5_parse("1.2.1000001", &p));
    CHECK(!np_f5_parse("a.b.c", &p));
    CHECK(!np_f5_parse("db.table.1.col.2.row", &p));
    CHECK(!np_f5_parse("db.table.1.col.2.row.3.extra", &p));
}

/* ------------------------------------------------- 定位 -- */
static void test_locate_xml(void)
{
    np_f5_path_t p;
    np_f5_range_t r;
    const char *want;
    CHECK(np_f5_parse(P_TR, &p));
    CHECK(np_f5_locate(&p, XML, sizeof XML - 1, &r));
    want = strstr(XML, "<w:tr>alpha");
    CHECK(r.start == (size_t)(want - XML));
    CHECK(r.end == r.start + strlen("<w:tr>alpha</w:tr>"));
    CHECK(r.line == 1 && r.col == (unsigned)r.start + 1u);

    /* 自闭合节点：区间退化为节点自身 */
    CHECK(np_f5_parse(P_TBL0, &p));
    CHECK(np_f5_locate(&p, XML, sizeof XML - 1, &r));
    want = strstr(XML, "<w:tbl/>");
    CHECK(r.start == (size_t)(want - XML));
    CHECK(r.end == r.start + strlen("<w:tbl/>"));

    /* 第二个同名兄弟的子节点 */
    CHECK(np_f5_parse("/word/document.xml#/w:document[0]/w:body[0]/w:tbl[1]/w:tr[1]", &p));
    CHECK(np_f5_locate(&p, XML, sizeof XML - 1, &r));
    want = strstr(XML, "<w:tr>beta");
    CHECK(r.start == (size_t)(want - XML));

    /* 注释 / CDATA / PI 跳过不影响后续匹配 */
    {
        const char *x = "<?xml version=\"1.0\"?><!--c--><d><![CDATA[<>]]><e>hi</e></d>";
        CHECK(np_f5_parse("/p.xml#/d[0]/e[0]", &p));
        CHECK(np_f5_locate(&p, x, strlen(x), &r));
        CHECK(r.start == (size_t)(strstr(x, "<e>") - x));
        CHECK(r.end == r.start + strlen("<e>hi</e>"));
    }

    /* 越界/缺失/损坏输入 fail-closed 且不动输出 */
    memset(&r, 0x5A, sizeof r);
    CHECK(np_f5_parse("/word/document.xml#/w:document[0]/w:body[0]/w:tbl[9]", &p));
    CHECK(!np_f5_locate(&p, XML, sizeof XML - 1, &r));
    CHECK(r.start == (size_t)-1 || r.start == 0x5A5A5A5A5A5A5A5Au);
    CHECK(np_f5_locate(&p, XML, 8, &r) == false);       /* 截断 XML */
    CHECK(!np_f5_locate(&p, XML, 0, &r));
    CHECK(!np_f5_locate(NULL, XML, sizeof XML - 1, &r));
    CHECK(!np_f5_locate(&p, NULL, 10, &r));
    CHECK(!np_f5_locate(&p, XML, sizeof XML - 1, NULL));
}

static void test_locate_cell(void)
{
    np_f5_path_t p;
    np_f5_range_t r;
    CHECK(np_f5_parse("Sheet1!B2", &p));
    CHECK(np_f5_locate(&p, CSV, sizeof CSV - 1, &r));
    CHECK(r.start == (size_t)(strstr(CSV, "E,") - CSV));
    CHECK(r.end == r.start + 1);
    CHECK(r.line == 2 && r.col == 3);

    CHECK(np_f5_parse("Sheet1!C3", &p));
    CHECK(np_f5_locate(&p, CSV, sizeof CSV - 1, &r));
    CHECK(r.start == (size_t)(strstr(CSV, "I\n") - CSV));
    CHECK(!np_f5_locate(&p, CSV, 4, &r));
    CHECK(np_f5_parse("Sheet1!D1", &p));
    CHECK(!np_f5_locate(&p, CSV, sizeof CSV - 1, &r));

    /* TSV 单列 */
    CHECK(np_f5_parse("S!B1", &p));
    CHECK(np_f5_locate(&p, "one\ttwo\n", 8, &r));
    CHECK(r.start == 4 && r.end == 7);

    /* table.col.row：空行分块，块内 1-based 行列 */
    CHECK(np_f5_parse("2.2.1", &p));
    CHECK(np_f5_locate(&p, BLOCKS, sizeof BLOCKS - 1, &r));
    CHECK(r.start == (size_t)(strstr(BLOCKS, "Y") - BLOCKS));
    CHECK(r.end == r.start + 1);
    CHECK(np_f5_parse("2.3.2", &p));
    CHECK(np_f5_locate(&p, BLOCKS, sizeof BLOCKS - 1, &r));
    CHECK(r.start == (size_t)(strstr(BLOCKS, "9") - BLOCKS));
    CHECK(np_f5_parse("3.1.1", &p));
    CHECK(!np_f5_locate(&p, BLOCKS, sizeof BLOCKS - 1, &r));
}

/* ------------------------------------------------- B5 对接 -- */
static void test_citation(void)
{
    np_citation_t c, c2;
    np_f5_range_t r, sentinel;
    char buf[512], excerpt[64], hsentinel[64];
    uint32_t h = 0;

    CHECK(np_f5_make_citation("report.docx", P_TR, &c));
    CHECK(c.kind == NP_CITE_STRUCT);
    CHECK(strcmp(c.file, "report.docx") == 0);
    CHECK(strcmp(c.path, P_TR) == 0);
    np_citation_format(&c, buf, sizeof buf);
    CHECK(strstr(buf, "#") != NULL);
    CHECK(np_citation_parse(buf, &c2));
    CHECK(c2.kind == NP_CITE_STRUCT && strcmp(c2.path, P_TR) == 0);

    CHECK(np_f5_verify(&c, XML, sizeof XML - 1, &r, excerpt, sizeof excerpt, &h));
    CHECK(strcmp(excerpt, "<w:tr>alpha</w:tr>") == 0);
    CHECK(h != 0);
    CHECK(r.start == c.start || c.start == 0);         /* B5 允许未绑定范围 */

    /* 哈希绑定后：一致通过，不一致丢弃 */
    c2 = c;
    c2.excerpt_hash = h;
    CHECK(np_f5_verify(&c2, XML, sizeof XML - 1, NULL, excerpt, sizeof excerpt, NULL));
    c2.excerpt_hash = h ^ 1u;
    memset(&sentinel, 0x5A, sizeof sentinel);
    memset(hsentinel, 0x5A, sizeof hsentinel);
    {
        np_f5_range_t keep = sentinel;
        char exkeep[64];
        memcpy(exkeep, hsentinel, sizeof exkeep);
        CHECK(!np_f5_verify(&c2, XML, sizeof XML - 1, &keep, exkeep,
                            sizeof exkeep, NULL));
        CHECK(keep.start == sentinel.start);
        CHECK(exkeep[0] == (char)0x5A);
    }

    /* 范围绑定不匹配 / 错误 kind / 空文本 / 缓冲过小 */
    c2 = c; c2.start = 999; c2.end = 1000;
    CHECK(!np_f5_verify(&c2, XML, sizeof XML - 1, NULL, excerpt, sizeof excerpt, NULL));
    c2 = c; c2.kind = NP_CITE_OFFSET;
    CHECK(!np_f5_verify(&c2, XML, sizeof XML - 1, NULL, excerpt, sizeof excerpt, NULL));
    CHECK(!np_f5_verify(&c, XML, 4, NULL, excerpt, sizeof excerpt, NULL));
    CHECK(!np_f5_verify(&c, XML, sizeof XML - 1, NULL, excerpt, 4, NULL));

    CHECK(!np_f5_make_citation("", P_TR, &c2));
    CHECK(!np_f5_make_citation("a.docx", "bad-path", &c2));
    CHECK(!np_f5_make_citation("a.docx", P_TR, NULL));
    CHECK(!np_f5_verify(NULL, XML, sizeof XML - 1, NULL, excerpt, sizeof excerpt, NULL));
}

static void test_readback(void)
{
    np_f5_range_t r;
    char ex[16];
    uint32_t h = 0;
    r.start = 0; r.end = 5;
    CHECK(np_f5_readback("abcde", 5, &r, ex, sizeof ex, &h));
    CHECK(strcmp(ex, "abcde") == 0 && h != 0);
    r.end = 6;
    CHECK(!np_f5_readback("abcde", 5, &r, ex, sizeof ex, &h)); /* OOB */
    r.end = 5;
    CHECK(!np_f5_readback("abcde", 5, &r, ex, 5, &h));        /* 截断保护 */
    r.start = r.end = 2;
    CHECK(!np_f5_readback("abcde", 5, &r, ex, sizeof ex, &h));
    CHECK(!np_f5_readback(NULL, 5, &r, ex, sizeof ex, &h));
    CHECK(!np_f5_readback("abcde", 5, NULL, ex, sizeof ex, &h));
    CHECK(!np_f5_readback("abcde", 5, &r, NULL, sizeof ex, &h));
    CHECK(strcmp(np_f5_kind_name(NP_F5_XML), "XML") == 0);
    CHECK(strcmp(np_f5_kind_name(NP_F5_SHEET), "SHEET") == 0);
    CHECK(strcmp(np_f5_kind_name(NP_F5_TABLE), "TABLE") == 0);
    CHECK(strcmp(np_f5_kind_name((np_f5_kind_t)99), "?") == 0);
}

int main(void)
{
    test_parse_xml();
    test_parse_sheet();
    test_parse_table();
    test_locate_xml();
    test_locate_cell();
    test_citation();
    test_readback();
    printf("test_f5path: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
