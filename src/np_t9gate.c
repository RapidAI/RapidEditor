/* np_t9gate.c — T9: 自动更新与黄金样本回归联动（门禁 + 审计日志）。
 *
 * 11 项进程内检查（与 test_r8_golden / test_dc9_golden / test_f9_golden 的
 * 核心校验点同源，复用主程序已链接的库，不 spawn 测试进程）：
 *   R8 ×6：五个 ISA 的 objdump golden 解析契约 + 手工构造 ELF 头的架构识别
 *   F9 ×5：docx/xlsx 结构树、四类格式识别、SQLite schema
 *   DC9 ×1：等价验证 golden 往返自洽（fixture 无关，纯确定性）
 *
 * 样例目录：调用方注入（桌面构建传 "tests/golden"）。目录缺失或 docx/xlsx/
 * db 三个关键样例全部打不开 → BLOCKED（fail-closed）；个别样例缺失 → 该项
 * FAILED，整体 FAILED。
 */
#include "np_t9gate.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "np_disasm.h"
#include "np_probe.h"
#include "np_ooxml.h"
#include "np_sqlite.h"
#include "np_deq.h"

#ifdef _WIN32
/* fopen 在 MSVC /W4 下触发 C4996；用 fopen_s 包装（与 np_t8audit.c 一致）。 */
static FILE *t9_fopen(const char *path, const char *mode)
{
    FILE *fp = NULL;
    if (fopen_s(&fp, path, mode) != 0) return NULL;
    return fp;
}
#else
static FILE *t9_fopen(const char *path, const char *mode) { return fopen(path, mode); }
#endif

/* ---------------- 小工具 ---------------- */

static void chk(np_t9_gate_t *g, const char *suite, const char *name,
                bool ok, const char *detail)
{
    if (g->nchecks >= NP_T9_MAX_CHECKS) return;   /* 理论上不会到（11 项） */
    np_t9_check_t *c = &g->checks[g->nchecks++];
    snprintf(c->suite, sizeof c->suite, "%s", suite);
    snprintf(c->name, sizeof c->name, "%s", name);
    c->ok = ok;
    snprintf(c->detail, sizeof c->detail, "%s", ok ? "" : detail);
    if (ok) g->npassed++;
}

/* 读整个文件（样例都很小，≤ 数百 KB）。返回 malloc 缓冲，失败返回 NULL。 */
static unsigned char *read_whole(const char *path, size_t *len)
{
    FILE *f = t9_fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long n = ftell(f);
    if (n < 0 || n > 8 * 1024 * 1024) { fclose(f); return NULL; }
    rewind(f);
    unsigned char *buf = (unsigned char *)malloc((size_t)n + 1);
    if (!buf) { fclose(f); return NULL; }
    if (fread(buf, 1, (size_t)n, f) != (size_t)n) {
        fclose(f); free(buf); return NULL;
    }
    fclose(f);
    *len = (size_t)n;
    return buf;
}

/* ---------------- R8：objdump golden 解析契约 ---------------- */

typedef struct {
    uint64_t addr;
    size_t   size;
    const char *frag;
} t9_expect_t;

typedef struct {
    const t9_expect_t *ex;
    size_t n, i;
    bool ok;
    char bad[120];
} t9_scan_ctx;

static void t9_on_insn(const np_disasm_insn_t *ins, void *user)
{
    t9_scan_ctx *c = (t9_scan_ctx *)user;
    if (!c->ok) return;
    if (c->i >= c->n) {
        c->ok = false;
        snprintf(c->bad, sizeof c->bad, "多出的指令行: %.40s", ins->text);
        return;
    }
    const t9_expect_t *e = &c->ex[c->i++];
    if (ins->addr != e->addr || ins->size != e->size ||
        !strstr(ins->text, e->frag) || ins->source != NP_DSRC_OBJDUMP) {
        c->ok = false;
        snprintf(c->bad, sizeof c->bad,
                 "第 %d 行不匹配 (addr=%llu size=%d)",
                 (int)c->i, (unsigned long long)ins->addr, (int)ins->size);
    }
}

/* 逐行解析 golden 文件并按期望表核对。路径不存在返回 false（detail 已写）。 */
static bool scan_disasm_golden(const char *path, const t9_expect_t *ex,
                               size_t n, size_t *parsed_lines, char *bad,
                               size_t badcap)
{
    FILE *f = t9_fopen(path, "rb");
    if (!f) {
        snprintf(bad, badcap, "样例缺失: %.70s", path);
        return false;
    }
    t9_scan_ctx c = { ex, n, 0, true, "" };
    char line[512];
    size_t parsed = 0;
    while (fgets(line, sizeof line, f)) {
        np_disasm_insn_t ins;
        if (!np_disasm_parse_objdump_line(line, &ins)) continue;
        ++parsed;
        t9_on_insn(&ins, &c);
    }
    fclose(f);
    if (c.ok && c.i != n) {
        c.ok = false;
        snprintf(bad, badcap, "指令行数 %d != 期望 %d", (int)c.i, (int)n);
    }
    if (!c.ok && c.bad[0])
        snprintf(bad, badcap, "%s", c.bad);
    *parsed_lines = parsed;
    return c.ok;
}

static void run_r8(np_t9_gate_t *g, const char *dir)
{
    static const t9_expect_t ex_x64[] = {
        { 0x401000, 5, "mov" }, { 0x401005, 4, "add" },
        { 0x401009, 1, "ret" }, { 0x40100a, 1, "nop" }
    };
    static const t9_expect_t ex_arm[] = {
        { 0x10000, 4, "ldr" }, { 0x10004, 4, "bx" }, { 0x10008, 4, "mov" }
    };
    static const t9_expect_t ex_a64[] = {
        { 0x400000, 4, "nop" }, { 0x400004, 4, "add" }, { 0x400008, 4, "ret" }
    };
    static const t9_expect_t ex_mips[] = {
        { 0x400000, 4, "lw" }, { 0x400004, 4, "jr" }, { 0x400008, 4, "nop" }
    };
    static const t9_expect_t ex_la[] = {
        { 0x12000000, 4, "addi.d" }, { 0x12000004, 4, "addi.d" },
        { 0x12000008, 4, "syscall" }
    };
    struct { const char *file; const t9_expect_t *ex; size_t n; } cases[] = {
        { "disasm_x64.txt",        ex_x64,  4 },
        { "disasm_arm.txt",        ex_arm,  3 },
        { "disasm_aarch64.txt",    ex_a64,  3 },
        { "disasm_mips_be.txt",    ex_mips, 3 },
        { "disasm_loongarch.txt",  ex_la,   3 }
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        char path[512], bad[120];
        size_t parsed = 0;
        snprintf(path, sizeof path, "%s/%s", dir, cases[i].file);
        bool ok = scan_disasm_golden(path, cases[i].ex, cases[i].n,
                                     &parsed, bad, sizeof bad);
        char name[80];
        snprintf(name, sizeof name, "R8 反汇编契约 %.22s", cases[i].file);
        chk(g, "R8", name, ok, ok ? "" : bad);
    }

    /* 手工构造 ELF 头的架构识别（与 test_r8 的 test_arch_recognition 同源） */
    unsigned char elf[256];
    memset(elf, 0, sizeof elf);
    memcpy(elf, "\x7f" "ELF", 4);
    elf[4] = 2;                    /* ELFCLASS64 */
    elf[5] = 1;                    /* little endian */
    elf[0x10] = 2; elf[0x11] = 0;  /* ET_EXEC */
    elf[0x12] = 0x3e; elf[0x13] = 0;  /* EM_X86_64 */
    elf[0x14] = 1;                 /* version */
    np_probe_result_t p;
    np_probe(elf, sizeof elf, "prog.bin", &p);
    bool ok1 = (p.prog.arch == NP_PARCH_X64 && p.confidence >= 70);

    memset(elf, 0, sizeof elf);
    memcpy(elf, "\x7f" "ELF", 4);
    elf[4] = 2; elf[5] = 0;        /* big endian */
    elf[0x12] = 0x08; elf[0x13] = 0;  /* EM_MIPS */
    np_probe(elf, sizeof elf, "mips.bin", &p);
    bool ok2 = (p.prog.arch == NP_PARCH_MIPS);
    chk(g, "R8", "R8 架构识别 (ELF x64/MIPS)", ok1 && ok2,
        ok1 && ok2 ? "" : "程序头识别偏离黄金预期");
}

/* ---------------- F9：OOXML / 格式识别 / SQLite ---------------- */

static bool ox_find_label(const np_ox_doc_t *d, const char *sub)
{
    for (int i = 0; i < d->nnodes; i++)
        if (strstr(d->nodes[i].label, sub)) return true;
    return false;
}

static void run_f9(np_t9_gate_t *g, const char *dir)
{
    static np_ox_doc_t doc;      /* 大结构，static 避 MSVC 1MB 栈 */
    char path[512], bad[120];
    bad[0] = '\0';

    /* docx 结构树 */
    snprintf(path, sizeof path, "%s/golden.docx", dir);
    bool ok = false;
    FILE *probe = t9_fopen(path, "rb");
    bool have_docx = (probe != NULL);
    if (probe) fclose(probe);
    if (have_docx) {
        if (np_ox_parse_file(path, &doc) == NP_OX_OK && doc.valid &&
            doc.kind == NP_OX_WORD &&
            strcmp(doc.main_part, "word/document.xml") == 0 &&
            doc.nparts >= 4 &&
            np_ox_find_part(&doc, "word/document.xml") != NULL &&
            ox_find_label(&doc, "Quarterly Report") &&
            ox_find_label(&doc, "Revenue grew 12 percent") &&
            ox_find_label(&doc, "Approved by board"))
            ok = true;
        else
            snprintf(bad, sizeof bad, "docx 结构树偏离黄金预期");
    } else {
        snprintf(bad, sizeof bad, "样例缺失: golden.docx");
    }
    chk(g, "F9", "F9 docx 结构树", ok, ok ? "" : bad);

    /* xlsx 结构树 */
    ok = false; bad[0] = '\0';
    snprintf(path, sizeof path, "%s/golden.xlsx", dir);
    probe = t9_fopen(path, "rb");
    bool have_xlsx = (probe != NULL);
    if (probe) fclose(probe);
    if (have_xlsx) {
        if (np_ox_parse_file(path, &doc) == NP_OX_OK && doc.valid &&
            doc.kind == NP_OX_EXCEL &&
            strcmp(doc.main_part, "xl/workbook.xml") == 0 &&
            ox_find_label(&doc, "sheet"))
            ok = true;
        else
            snprintf(bad, sizeof bad, "xlsx 结构树偏离黄金预期");
    } else {
        snprintf(bad, sizeof bad, "样例缺失: golden.xlsx");
    }
    chk(g, "F9", "F9 xlsx 结构树", ok, ok ? "" : bad);

    /* 格式识别（docx/xlsx/pptx → OOXML；golden_full.db → SQLite） */
    ok = true; bad[0] = '\0';
    struct { const char *file; np_format_kind_t kind; } cases[] = {
        { "golden.docx", NP_FMT_OOXML },
        { "golden.xlsx", NP_FMT_OOXML },
        { "golden.pptx", NP_FMT_OOXML },
        { "golden_full.db", NP_FMT_SQLITE }
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        size_t len = 0;
        snprintf(path, sizeof path, "%s/%s", dir, cases[i].file);
        unsigned char *b = read_whole(path, &len);
        if (!b) { ok = false; snprintf(bad, sizeof bad, "样例缺失: %.50s",
                                       cases[i].file); break; }
        np_probe_result_t pr;
        np_probe(b, len, cases[i].file, &pr);
        free(b);
        if (pr.fmt.kind != cases[i].kind) {
            ok = false;
            snprintf(bad, sizeof bad, "格式识别偏离: %.40s", cases[i].file);
            break;
        }
    }
    chk(g, "F9", "F9 格式识别 ×4", ok, ok ? "" : bad);

    /* SQLite schema */
    ok = false; bad[0] = '\0';
    snprintf(path, sizeof path, "%s/golden_full.db", dir);
    probe = t9_fopen(path, "rb");
    bool have_db = (probe != NULL);
    if (probe) fclose(probe);
    if (have_db) {
        size_t len = 0;
        unsigned char *b = read_whole(path, &len);
        if (b) {
            np_db_schema_t s;
            if (np_db_parse(b, len, &s) == NP_DB_OK && s.valid && !s.wal &&
                s.page_size == 4096 && s.ntables == 3) {
                const np_db_table_t *users = np_db_find_table(&s, "users");
                if (users && users->ncols == 4 && users->cols[0].pk)
                    ok = true;
            }
            if (!ok) snprintf(bad, sizeof bad, "SQLite schema 偏离黄金预期");
            free(b);
        } else {
            snprintf(bad, sizeof bad, "读取失败: golden_full.db");
        }
    } else {
        snprintf(bad, sizeof bad, "样例缺失: golden_full.db");
    }
    chk(g, "F9", "F9 SQLite schema", ok, ok ? "" : bad);
}

/* ---------------- DC9：等价验证 golden 自洽（fixture 无关） ---------------- */

/* 与 test_dc9_golden 同源的关键点集：checksum 函数的 7 个语义锚点。 */
static const char *const k_dc9_kp[] = {
    "prologue", "load argument from stack", "compare with zero",
    "return early if null", "compute length", "loop over bytes",
    "accumulate checksum"
};

static void run_dc9(np_t9_gate_t *g)
{
    /* make_golden + match 往返自洽；再验证反例必不匹配。 */
    np_deq_golden_t golden = np_deq_make_golden("x64", "checksum",
                                                k_dc9_kp, 7);
    bool ok = np_deq_match_golden(&golden, k_dc9_kp, 7);
    const char *const wrong[] = { "totally different", "nothing relevant" };
    bool ok2 = !np_deq_match_golden(&golden, wrong, 2);
    chk(g, "DC9", "DC9 golden 往返自洽", ok && ok2,
        ok && ok2 ? "" : "等价验证 golden 往返偏离");
}

/* ---------------- 门禁主流程 ---------------- */

void np_t9_gate_init(np_t9_gate_t *g, const char *app_version)
{
    if (!g) return;
    memset(g, 0, sizeof *g);
    if (app_version)
        snprintf(g->app_version, sizeof g->app_version, "%s", app_version);
}

int np_t9_gate_run(np_t9_gate_t *g, const char *fixtures_dir)
{
    if (!g || !fixtures_dir || !fixtures_dir[0]) return g ? g->state : NP_T9_IDLE;

    g->nchecks = 0;
    g->npassed = 0;
    g->error[0] = '\0';
    snprintf(g->fixtures_dir, sizeof g->fixtures_dir, "%s", fixtures_dir);
    g->state = NP_T9_RUNNING;

    /* fail-closed 探测：目录里至少要有 golden.docx（三个关键样例之一）。
     * 打不开 → BLOCKED（环境未就绪），不做半套检查。 */
    char probe_path[512];
    snprintf(probe_path, sizeof probe_path, "%s/golden.docx", fixtures_dir);
    FILE *probe = t9_fopen(probe_path, "rb");
    if (!probe) {
        snprintf(g->error, sizeof g->error,
                 "黄金样例目录不可用（缺 golden.docx）：%s", fixtures_dir);
        g->state = NP_T9_BLOCKED;
        /* 记一条汇总行，让 UI 有内容可显示 */
        chk(g, "GATE", "黄金样例目录", false, g->error);
        return g->state;
    }
    fclose(probe);

    run_r8(g, fixtures_dir);
    run_f9(g, fixtures_dir);
    run_dc9(g);

    g->state = (g->npassed == g->nchecks && g->nchecks > 0)
               ? NP_T9_PASSED : NP_T9_FAILED;
    return g->state;
}

bool np_t9_gate_allows(const np_t9_gate_t *g)
{
    return g && g->state == NP_T9_PASSED;
}

/* ---------------- 更新日志 ---------------- */

void np_t9_journal_init(np_t9_journal_t *j)
{
    if (j) memset(j, 0, sizeof *j);
}

bool np_t9_journal_record(np_t9_journal_t *j, const char *version,
                          int result, long ts)
{
    if (!j || !version || !version[0] || strlen(version) >= sizeof j->e[0].version)
        return false;
    if (strchr(version, '|') || strchr(version, ';'))
        return false;                    /* 序列化保留字，reject */
    if (result != NP_T9_PASSED && result != NP_T9_FAILED &&
        result != NP_T9_BLOCKED)
        return false;
    /* 满时丢最旧（尾部），其余整体后移一格。 */
    if (j->n >= NP_T9_JOURNAL_MAX) {
        memmove(&j->e[1], &j->e[0],
                sizeof(np_t9_journal_entry_t) * (size_t)(NP_T9_JOURNAL_MAX - 1));
        j->n = NP_T9_JOURNAL_MAX;
        j->e[0] = (np_t9_journal_entry_t){ 0 };
    } else {
        memmove(&j->e[1], &j->e[0],
                sizeof(np_t9_journal_entry_t) * (size_t)j->n);
        j->n++;
    }
    np_t9_journal_entry_t *e = &j->e[0];
    snprintf(e->version, sizeof e->version, "%s", version);
    e->ts = ts;
    e->result = result;
    e->installed = false;
    e->rolled_back = false;
    e->overridden = false;
    return true;
}

/* 最近一条满足谓词的条目下标；没找到返回 -1。 */
static int find_entry(const np_t9_journal_t *j, const char *version,
                      bool want_installed, bool want_rolled_back)
{
    if (!j || !version || !version[0]) return -1;
    for (int i = 0; i < j->n; i++) {
        const np_t9_journal_entry_t *e = &j->e[i];
        if (strcmp(e->version, version) == 0 &&
            e->installed == want_installed &&
            e->rolled_back == want_rolled_back)
            return i;
    }
    return -1;
}

bool np_t9_journal_rollback(np_t9_journal_t *j, const char *version)
{
    int i = find_entry(j, version, true, false);
    if (i < 0) return false;
    j->e[i].rolled_back = true;
    return true;
}

bool np_t9_journal_mark_installed(np_t9_journal_t *j, const char *version)
{
    int i = find_entry(j, version, false, false);
    if (i < 0) return false;
    j->e[i].installed = true;
    return true;
}

bool np_t9_alert_text(const np_t9_journal_t *j, char *out, size_t cap)
{
    bool need = false;
    if (j) {
        for (int i = 0; i < j->n && i < 3; i++) {
            if (j->e[i].rolled_back || j->e[i].overridden) { need = true; break; }
        }
    }
    if (!out || cap == 0) return need;
    out[0] = '\0';
    if (!need) return false;
    size_t pos = 0;
    for (int i = 0; i < j->n && i < 3; i++) {
        const np_t9_journal_entry_t *e = &j->e[i];
        if (!e->rolled_back && !e->overridden) continue;
        int w = snprintf(out + pos, cap - pos, "%s%s（%s）",
                         pos ? "；" : "", e->version,
                         e->rolled_back ? "已回滚" : "人工放行");
        if (w < 0 || (size_t)w >= cap - pos) break;
        pos += (size_t)w;
    }
    return need;
}

/* ---------------- 持久化 ---------------- */

/* entry → "v|ts|result|i|rb|ov"；非法字符拒绝。 */
static bool entry_pack(const np_t9_journal_entry_t *e, char *out, size_t cap)
{
    if (strchr(e->version, '|') || strchr(e->version, ';')) return false;
    int w = snprintf(out, cap, "%s|%ld|%d|%d|%d|%d",
                     e->version, e->ts, e->result,
                     e->installed ? 1 : 0, e->rolled_back ? 1 : 0,
                     e->overridden ? 1 : 0);
    return w >= 0 && (size_t)w < cap;
}

bool np_t9_journal_save(const np_t9_journal_t *j, char *out, size_t cap)
{
    if (!j || !out || cap == 0) return false;
    out[0] = '\0';
    size_t pos = 0;
    for (int i = 0; i < j->n; i++) {
        char seg[96];
        if (!entry_pack(&j->e[i], seg, sizeof seg)) return false;
        size_t len = strlen(seg);
        if (pos + len + 2 >= cap) return false;      /* 整体拒绝，不截断 */
        if (pos) out[pos++] = ';';
        memcpy(out + pos, seg, len + 1);
        pos += len;
    }
    return true;
}

bool np_t9_journal_load(np_t9_journal_t *j, const char *s)
{
    if (!j || !s) return false;
    np_t9_journal_t tmp;
    np_t9_journal_init(&tmp);
    if (!s[0]) { *j = tmp; return true; }            /* 空串 = 空日志，合法 */

    char buf[512];
    size_t slen = strlen(s);
    if (slen >= sizeof buf) return false;            /* 整体拒绝，不截断 */
    memcpy(buf, s, slen + 1);

    char *save = NULL;
    (void)save;
    /* 自己切分：MSVC strtok_s / POSIX strtok_r 不可移植，手写 ';' 切分。 */
    char *p = buf;
    while (p) {
        char *seg = p;
        char *next = strchr(p, ';');
        if (next) { *next = '\0'; next++; }

        /* seg: version|ts|result|i|rb|ov */
        char *f[6];
        int nf = 0;
        char *fp = seg;
        for (;;) {
            if (nf >= 6) { return false; }
            f[nf++] = fp;
            char *bar = strchr(fp, '|');
            if (!bar) break;
            *bar = '\0';
            fp = bar + 1;
        }
        if (nf != 6) return false;
        if (!f[0][0] || strchr(f[0], '|')) return false;
        if (strlen(f[0]) >= sizeof tmp.e[0].version) return false;
        char *end = NULL;
        long ts = strtol(f[1], &end, 10);
        if (!end || *end != '\0') return false;
        if (f[2][1] != '\0') return false;           /* result 单字符 */
        int result = f[2][0] - '0';
        if (result != NP_T9_PASSED && result != NP_T9_FAILED &&
            result != NP_T9_BLOCKED)
            return false;
        for (int k = 3; k < 6; k++) {
            if (f[k][0] != '0' && f[k][0] != '1') return false;
            if (f[k][1] != '\0') return false;
        }
        if (tmp.n >= NP_T9_JOURNAL_MAX) return false; /* 超量整体拒绝 */
        np_t9_journal_entry_t *e = &tmp.e[tmp.n++];
        memset(e, 0, sizeof *e);
        snprintf(e->version, sizeof e->version, "%s", f[0]);
        e->ts = ts;
        e->result = result;
        e->installed = f[3][0] == '1';
        e->rolled_back = f[4][0] == '1';
        e->overridden = f[5][0] == '1';
        p = next;
    }
    *j = tmp;
    return true;
}
