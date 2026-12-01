/* test_f5ooxml.c — F2→F5 端到端证据回跳（黄金样本，只读）。
 * 覆盖：F2 真实节点路径白名单/部件内存解包/part_offset 交叉校验/B5 绑定/
 * CRC32 回读/前导斜杠规范化/Word+Excel/CRC 失效/畸形与越界 fail-closed。
 */
#include "np_f5ooxml.h"
#include "np_ooxml.h"
#include "np_integrity.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks = 0, fails = 0;
#define CHECK(x) do { ++checks; if (!(x)) { \
    printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); ++fails; } } while (0)

#ifdef _WIN32
static FILE *tf_open(const char *p) {
    FILE *f = NULL;
    return fopen_s(&f, p, "rb") == 0 ? f : NULL;
}
#else
static FILE *tf_open(const char *p) { return fopen(p, "rb"); }
#endif

static bool tf_read(const char *path, unsigned char *buf, size_t cap, size_t *len) {
    FILE *f = tf_open(path);
    if (!f) return false;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return false; }
    long n = ftell(f);
    if (n < 0 || (size_t)n > cap) { fclose(f); return false; }
    rewind(f);
    if (n && fread(buf, 1, (size_t)n, f) != (size_t)n) { fclose(f); return false; }
    fclose(f);
    *len = (size_t)n;
    return true;
}

/* 从 F2 解析结果里取指定类型的第一个节点路径。 */
static const char *node_path(const char *file, np_ox_node_type_t t,
                             np_ox_doc_t *doc) {
    np_ox_status_t st = np_ox_parse_file(file, doc);
    if (st != NP_OX_OK) return NULL;
    for (int i = 0; i < doc->nnodes; i++)
        if (doc->nodes[i].type == t) return doc->nodes[i].path;
    return NULL;
}

static void test_word_table(void) {
    np_ox_doc_t *doc = (np_ox_doc_t *)malloc(sizeof *doc);
    np_f5ox_result_t r;
    const char *path;
    CHECK(doc != NULL);
    if (!doc) return;

    path = node_path("tests/golden/golden.docx", NP_OX_NODE_TABLE, doc);
    CHECK(path != NULL);
    if (path) {
        memset(&r, 0x5A, sizeof r);
        CHECK(np_f5ox_verify_file("tests/golden/golden.docx", path, 0, &r));
        CHECK(r.status == NP_F5OX_OK);
        CHECK(strcmp(r.part, "word/document.xml") == 0);
        CHECK(strncmp(r.path, "word/document.xml#", 18) == 0);
        CHECK(r.node_type == NP_OX_NODE_TABLE);
        CHECK(strstr(r.path, "w:tbl[0]") != NULL);
        CHECK(r.f2_offset == r.range.start);
        CHECK(r.anchor_offset == r.f2_offset);
        CHECK(strcmp(r.anchor_part, "word/document.xml") == 0);
        CHECK(r.range.end > r.range.start);
        CHECK(r.range.line >= 1 && r.range.line <= 10); /* 样本 XML 含换行 */
        CHECK(r.range.col >= 1);
        CHECK(strstr(r.excerpt, "<w:tbl>") != NULL);
        CHECK(r.hash != 0);
        CHECK(r.citation.kind == NP_CITE_STRUCT);
        CHECK(r.citation.start == r.range.start);
        CHECK(r.citation.end == r.range.end);
        CHECK(r.citation.excerpt_hash == r.hash);
        CHECK(strcmp(r.citation.file, "golden.docx") == 0);
        CHECK(strcmp(r.label, "w:tbl") == 0);
        CHECK(strcmp(np_f5ox_status_name(r.status), "OK") == 0);

        /* 省略前导斜杠也应命中同一节点、同一哈希。 */
        {
            np_f5ox_result_t r2;
            char alt[NP_F5_PATH_CAP];
            snprintf(alt, sizeof alt, "%s", path + 1);
            CHECK(alt[0] != '/');
            CHECK(np_f5ox_verify_file("tests/golden/golden.docx", alt, 0, &r2));
            CHECK(r2.status == NP_F5OX_OK);
            CHECK(r2.hash == r.hash);
            CHECK(r2.range.start == r.range.start);
        }
    }
    free(doc);
}

static void test_word_nodes(void) {
    static const np_ox_node_type_t kinds[] = {
        NP_OX_NODE_PARAGRAPH, NP_OX_NODE_STYLE, NP_OX_NODE_ROW,
        NP_OX_NODE_CELL, NP_OX_NODE_SECTION
    };
    for (size_t k = 0; k < sizeof kinds / sizeof kinds[0]; k++) {
        np_ox_doc_t *doc = (np_ox_doc_t *)malloc(sizeof *doc);
        np_f5ox_result_t r;
        const char *path;
        CHECK(doc != NULL);
        if (!doc) continue;
        path = node_path("tests/golden/golden.docx", kinds[k], doc);
        CHECK(path != NULL);
        if (path) {
            CHECK(np_f5ox_verify_file("tests/golden/golden.docx", path, 0, &r));
            CHECK(r.status == NP_F5OX_OK);
            CHECK(r.node_type == kinds[k]);
            CHECK(r.f2_offset == r.range.start);
            CHECK(r.hash != 0);
            CHECK(r.excerpt[0] == '<');
            CHECK(r.citation.excerpt_hash == r.hash);
        }
        free(doc);
    }
}

static void test_excel_sheet(void) {
    np_ox_doc_t *doc = (np_ox_doc_t *)malloc(sizeof *doc);
    np_f5ox_result_t r;
    const char *path;
    CHECK(doc != NULL);
    if (!doc) return;
    path = node_path("tests/golden/golden.xlsx", NP_OX_NODE_SHEET, doc);
    CHECK(path != NULL);
    if (path) {
        CHECK(np_f5ox_verify_file("tests/golden/golden.xlsx", path, 0, &r));
        CHECK(r.status == NP_F5OX_OK);
        CHECK(strcmp(r.part, "xl/workbook.xml") == 0);
        CHECK(r.node_type == NP_OX_NODE_SHEET);
        CHECK(r.f2_offset == r.range.start);
        CHECK(strstr(r.excerpt, "<sheet") != NULL);
        CHECK(r.hash != 0);
    }
    free(doc);
}

static void test_crc_and_mem(void) {
    unsigned char *zip = (unsigned char *)malloc((size_t)NP_OX_MAX_ZIP);
    size_t n = 0;
    np_f5ox_result_t r;
    uint32_t crc;
    const char *good = "/word/document.xml#/w:document[0]/w:body[0]/w:tbl[0]";
    CHECK(zip != NULL);
    if (!zip) return;
    CHECK(tf_read("tests/golden/golden.docx", zip, (size_t)NP_OX_MAX_ZIP, &n));
    CHECK(n > 0);
    crc = np_crc32(zip, n);
    CHECK(crc != 0);

    CHECK(np_f5ox_verify_file("tests/golden/golden.docx", good, crc, &r));
    CHECK(r.status == NP_F5OX_OK);
    CHECK(r.hash != 0);

    /* 期望 CRC 不匹配：文档已变更，先拒绝。 */
    memset(&r, 0x5A, sizeof r);
    CHECK(!np_f5ox_verify_file("tests/golden/golden.docx", good, crc ^ 1u, &r));
    CHECK(r.status == NP_F5OX_ERR_CRC);
    CHECK(r.excerpt[0] == 0 && r.hash == 0);

    /* 内存入口：同一结论。 */
    memset(&r, 0x5A, sizeof r);
    CHECK(np_f5ox_verify_mem(zip, n, good, &r));
    CHECK(r.status == NP_F5OX_OK);
    CHECK(r.f2_offset == r.range.start);
    CHECK(strcmp(r.citation.file, "memory.ooxml") == 0);

    /* 截断 zip 不能解析。 */
    memset(&r, 0x5A, sizeof r);
    CHECK(!np_f5ox_verify_mem(zip, 8, good, &r));
    CHECK(r.status == NP_F5OX_ERR_PARSE);
    CHECK(r.excerpt[0] == 0 && r.hash == 0);
    free(zip);
}

static void test_fail_closed(void) {
    np_f5ox_result_t r;
    const char *good = "/word/document.xml#/w:document[0]/w:body[0]/w:tbl[0]";

    memset(&r, 0x5A, sizeof r);
    CHECK(!np_f5ox_verify_file("tests/golden/__missing__.docx", good, 0, &r));
    CHECK(r.status == NP_F5OX_ERR_OPEN);
    CHECK(r.excerpt[0] == 0 && r.hash == 0 && r.citation.file[0] == 0);

    memset(&r, 0x5A, sizeof r);
    CHECK(!np_f5ox_verify_file("tests/golden/golden.docx", "bad-no-hash", 0, &r));
    CHECK(r.status == NP_F5OX_ERR_ARG);

    memset(&r, 0x5A, sizeof r);
    CHECK(!np_f5ox_verify_file("tests/golden/golden.docx", "", 0, &r));
    CHECK(r.status == NP_F5OX_ERR_ARG);

    /* F2 里不存在的节点序号：白名单拒绝。 */
    memset(&r, 0x5A, sizeof r);
    CHECK(!np_f5ox_verify_file("tests/golden/golden.docx",
        "/word/document.xml#/w:document[0]/w:body[0]/w:tbl[9]", 0, &r));
    CHECK(r.status == NP_F5OX_ERR_NO_NODE);
    CHECK(r.excerpt[0] == 0 && r.hash == 0);

    /* 非 OPC 与加密包都不进入定位阶段。 */
    memset(&r, 0x5A, sizeof r);
    CHECK(!np_f5ox_verify_file("tests/golden/plain.zip", good, 0, &r));
    CHECK(r.status == NP_F5OX_ERR_PARSE);
    memset(&r, 0x5A, sizeof r);
    CHECK(!np_f5ox_verify_file("tests/golden/encrypted.docx", good, 0, &r));
    CHECK(r.status == NP_F5OX_ERR_PARSE);

    /* 参数门禁。 */
    CHECK(!np_f5ox_verify_file(NULL, good, 0, &r));
    CHECK(!np_f5ox_verify_file("tests/golden/golden.docx", NULL, 0, &r));
    CHECK(!np_f5ox_verify_file("tests/golden/golden.docx", good, 0, NULL));
    CHECK(!np_f5ox_verify_mem(NULL, 10, good, &r));
    CHECK(!np_f5ox_verify_mem((const unsigned char *)"x", 1, good, NULL));
}

static void test_sheet_cells(void) {
    const char *file = "tests/golden/golden_cells.xlsx";
    np_f5ox_result_t r, r2;
    np_ox_doc_t d;
    uint64_t sheet_anchor = 0;
    unsigned char *zip = (unsigned char *)malloc((size_t)NP_OX_MAX_ZIP);
    size_t n = 0;

    CHECK(np_ox_parse_file(file, &d) == NP_OX_OK);
    for (int i = 0; i < d.nnodes; i++)
        if (d.nodes[i].type == NP_OX_NODE_SHEET) {
            sheet_anchor = d.nodes[i].part_offset;
            break;
        }
    CHECK(sheet_anchor > 0);

    /* Sheet1!B3 → workbook rels → xl/worksheets/sheet1.xml 里的真实 <c>。 */
    memset(&r, 0x5A, sizeof r);
    CHECK(np_f5ox_verify_file(file, "Sheet1!B3", 0, &r));
    CHECK(r.status == NP_F5OX_OK);
    CHECK(strcmp(r.part, "xl/worksheets/sheet1.xml") == 0);
    CHECK(strcmp(r.anchor_part, "xl/workbook.xml") == 0);
    CHECK(r.anchor_offset == sheet_anchor);
    CHECK(r.node_type == NP_OX_NODE_SHEET);
    CHECK(strcmp(r.label, "B3") == 0);
    CHECK(strcmp(r.path, "Sheet1!B3") == 0);
    CHECK(strstr(r.excerpt, "<c r=\"B3\"") != NULL);
    CHECK(strstr(r.excerpt, "<v>42</v>") != NULL);
    CHECK(r.hash != 0);
    CHECK(r.range.end > r.range.start);
    CHECK(r.range.line >= 1 && r.range.col >= 1);
    CHECK(r.citation.kind == NP_CITE_STRUCT);
    CHECK(strcmp(r.citation.file, "golden_cells.xlsx") == 0);
    CHECK(strcmp(r.citation.path, "Sheet1!B3") == 0);
    CHECK(r.citation.start == r.range.start);
    CHECK(r.citation.end == r.range.end);
    CHECK(r.citation.excerpt_hash == r.hash);

    /* 内联字符串与公式单元格。 */
    CHECK(np_f5ox_verify_file(file, "Sheet1!A1", 0, &r2));
    CHECK(r2.status == NP_F5OX_OK);
    CHECK(strcmp(r2.label, "A1") == 0);
    CHECK(strstr(r2.excerpt, "<t>Alpha</t>") != NULL);
    CHECK(np_f5ox_verify_file(file, "1.3.3", 0, &r2));
    CHECK(r2.status == NP_F5OX_OK);
    CHECK(strcmp(r2.label, "C3") == 0);
    CHECK(strcmp(r2.path, "3.3.3") == 0 || strcmp(r2.path, "1.3.3") == 0);
    CHECK(strstr(r2.excerpt, "<f>B3*2</f>") != NULL);

    /* table.col.row 的第一段即工作表序号；与 sheet 名写法应一致。 */
    memset(&r2, 0, sizeof r2);
    CHECK(np_f5ox_verify_file(file, "2.2.2", 0, &r2));
    CHECK(r2.status == NP_F5OX_OK);
    CHECK(strcmp(r2.part, "xl/worksheets/sheet2.xml") == 0);
    CHECK(strcmp(r2.label, "B2") == 0);
    {
        np_f5ox_result_t rs;
        CHECK(np_f5ox_verify_file(file, "Data!B2", 0, &rs));
        CHECK(rs.status == NP_F5OX_OK);
        CHECK(rs.hash == r2.hash);
        CHECK(rs.range.start == r2.range.start);
    }

    /* CRC 门禁对 sheet 语法同样生效。 */
    CHECK(tf_read(file, zip, (size_t)NP_OX_MAX_ZIP, &n));
    CHECK(n > 0);
    {
        uint32_t crc = np_crc32(zip, n);
        memset(&r2, 0x5A, sizeof r2);
        CHECK(!np_f5ox_verify_file(file, "Sheet1!B3", crc ^ 1u, &r2));
        CHECK(r2.status == NP_F5OX_ERR_CRC);
        CHECK(r2.excerpt[0] == 0 && r2.hash == 0);
    }
    /* 内存入口。 */
    memset(&r2, 0, sizeof r2);
    CHECK(np_f5ox_verify_mem(zip, n, "Sheet1!B3", &r2));
    CHECK(r2.status == NP_F5OX_OK);
    CHECK(strcmp(r2.citation.file, "memory.ooxml") == 0);
    free(zip);

    /* 工作表/单元格不存在、表序号越界。 */
    memset(&r2, 0x5A, sizeof r2);
    CHECK(!np_f5ox_verify_file(file, "NoSuch!A1", 0, &r2));
    CHECK(r2.status == NP_F5OX_ERR_NO_SHEET);
    memset(&r2, 0x5A, sizeof r2);
    CHECK(!np_f5ox_verify_file(file, "Sheet1!Z9", 0, &r2));
    CHECK(r2.status == NP_F5OX_ERR_NO_CELL);
    CHECK(r2.excerpt[0] == 0 && r2.hash == 0);
    memset(&r2, 0x5A, sizeof r2);
    CHECK(!np_f5ox_verify_file(file, "9.1.1", 0, &r2));
    CHECK(r2.status == NP_F5OX_ERR_NO_SHEET);
    memset(&r2, 0x5A, sizeof r2);
    CHECK(!np_f5ox_verify_file(file, "Sheet1!A0", 0, &r2));
    CHECK(r2.status == NP_F5OX_ERR_ARG);

    /* 旧版 golden.xlsx 没有 rels/工作表；Word 包也拒绝 sheet 语法。 */
    memset(&r2, 0x5A, sizeof r2);
    CHECK(!np_f5ox_verify_file("tests/golden/golden.xlsx", "Sheet1!B3", 0, &r2));
    CHECK(r2.status == NP_F5OX_ERR_NO_PART);
    memset(&r2, 0x5A, sizeof r2);
    CHECK(!np_f5ox_verify_file("tests/golden/golden.docx", "Sheet1!B3", 0, &r2));
    CHECK(r2.status == NP_F5OX_ERR_NO_SHEET);
}

static void test_status_names(void) {
    static const np_f5ox_status_t all[] = {
        NP_F5OX_OK, NP_F5OX_ERR_ARG, NP_F5OX_ERR_OPEN, NP_F5OX_ERR_TOO_BIG,
        NP_F5OX_ERR_CRC, NP_F5OX_ERR_PARSE, NP_F5OX_ERR_NO_NODE,
        NP_F5OX_ERR_NO_SHEET, NP_F5OX_ERR_NO_CELL, NP_F5OX_ERR_ANCHOR,
        NP_F5OX_ERR_NO_PART, NP_F5OX_ERR_EXTRACT, NP_F5OX_ERR_LOCATE,
        NP_F5OX_ERR_DRIFT, NP_F5OX_ERR_READBACK, NP_F5OX_ERR_CITE
    };
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++) {
        const char *s = np_f5ox_status_name(all[i]);
        CHECK(s != NULL && *s != 0);
        CHECK(strcmp(s, "?") != 0);
    }
    CHECK(strcmp(np_f5ox_status_name((np_f5ox_status_t)999), "?") == 0);
}

int main(void) {
    test_word_table();
    test_word_nodes();
    test_excel_sheet();
    test_sheet_cells();
    test_crc_and_mem();
    test_fail_closed();
    test_status_names();
    printf("test_f5ooxml: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
