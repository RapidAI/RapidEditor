/* test_dc8_review.c — DC8 候选源码审查与生命周期单元测试（MSVC /W4 零警告） */
#include "np_dc8.h"

#include <stdio.h>
#include <string.h>

static int g_assertions = 0;
#define CHECK(x) do { g_assertions++; if (!(x)) { \
    fprintf(stderr, "FAIL L%d: %s\n", __LINE__, #x); return; } } while (0)

/* 会话与结果是大结构，用静态存储避免栈溢出（R4 曾踩此坑） */
static np_dc8_session_t g_s;
static np_dc_result_t   g_dc;
static np_dc2_result_t  g_dc2;
static np_dc2_result_t  g_dc2_bak;
static np_disasm_insn_t g_ins[9];

static void scpy_stub(char *dst, size_t cap, const char *src)
{
    size_t i = 0;
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    while (i + 1 < cap && src[i]) { dst[i] = src[i]; i++; }
    dst[i] = '\0';
}

static void fake_clock(char *buf, size_t cap, void *user)
{
    (void)user;
    scpy_stub(buf, cap, "2026-11-28T06:00:00");
}

static void fixture_init(void)
{
    static const char *txt[9] = {
        "push rbp", "mov rbp,rsp", "cmp eax,0x1", "je 401010", "call 401020",
        "jmp 401015", "mov eax,0x2", "pop rbp", "ret"
    };
    static const size_t off[9] = { 0, 1, 2, 3, 4, 5, 6, 7, 8 };
    static const uint64_t ad[9] = {
        0x401000, 0x401001, 0x401004, 0x401006, 0x401008,
        0x40100d, 0x401010, 0x401015, 0x401016
    };
    np_cfg_graph_t g;
    int i;
    memset(g_ins, 0, sizeof(g_ins));
    for (i = 0; i < 9; i++) {
        g_ins[i].offset = off[i];
        g_ins[i].addr = ad[i];
        g_ins[i].size = 1;
        snprintf(g_ins[i].text, sizeof(g_ins[i].text), "%s", txt[i]);
    }
    memset(&g, 0, sizeof(g));
    CHECK(np_cfg_build(g_ins, 9, NP_PARCH_X64, NULL, NULL, &g) == NP_CFG_OK);
    CHECK(np_dc_generate_builtin(g_ins, 9, &g, 0, "sample.bin", &g_dc) == NP_DC_OK);
    CHECK(np_dc2_generate_builtin(&g_dc, NP_DC2_C, "sample.bin", &g_dc2) == NP_DC2_OK);
    g_dc2_bak = g_dc2;
}

/* ---------- 生成文档：只读 + provenance ---------- */
static void test_open_readonly(void)
{
    memset(&g_s, 0, sizeof(g_s));
    np_dc8_init(&g_s, "sample.bin", fake_clock, NULL);
    CHECK(g_s.doc_state == NP_DC8_DOC_GENERATED);
    CHECK(g_s.readonly == true);
    CHECK(g_s.ncands == 0);
    CHECK(g_s.nevents == 1);
    CHECK(g_s.events[0].kind == NP_DC8_EV_INIT);
    CHECK(strcmp(g_s.events[0].timestamp, "2026-11-28T06:00:00") == 0);
    CHECK(strstr(g_s.events[0].detail, "sample.bin") != NULL);
    CHECK(strstr(g_s.events[0].detail, "只读") != NULL);
    CHECK(strcmp(g_s.source, "sample.bin") == 0);
}

/* ---------- 加入候选：provenance / DC5 状态 / 重复拒绝 ---------- */
static void test_add(void)
{
    memset(&g_s, 0, sizeof(g_s));
    fixture_init();
    np_dc8_init(&g_s, "sample.bin", fake_clock, NULL);

    /* DC5 未验证 → 强制「未验证候选」 */
    CHECK(np_dc8_add_candidate(&g_s, &g_dc2, false, "V2 等价", 0x1000,
                               fake_clock, NULL) == NP_DC8_OK);
    CHECK(g_s.ncands == 1);
    CHECK(g_s.cands[0].state == NP_DC8_PENDING);
    CHECK(strcmp(g_s.cands[0].dc5_level, "未验证候选") == 0);
    CHECK(g_s.cands[0].dc5_verified == false);
    CHECK(strcmp(g_s.cands[0].func_name, g_dc2.func_name) == 0);
    CHECK(g_s.cands[0].func_addr == g_dc2.func_addr);
    CHECK(g_s.cands[0].lang == NP_DC2_C);
    CHECK(g_s.cands[0].from_ai == false);
    CHECK(g_s.cands[0].base_revision == 0x1000);
    CHECK(strcmp(g_s.cands[0].code, g_dc2.code) == 0);

    /* 重复函数名拒绝 */
    CHECK(np_dc8_add_candidate(&g_s, &g_dc2, true, "V2 行为等价", 0x2000,
                               fake_clock, NULL) == NP_DC8_ERR_DUP);
    CHECK(g_s.ncands == 1);

    /* DC5 已验证 → 保留传入级别 */
    CHECK(np_dc8_add_candidate(&g_s, &g_dc2, true, "V2 行为等价", 0x2000,
                               fake_clock, NULL) == NP_DC8_ERR_DUP); /* 仍重复 */
    /* 造一个不同函数名的候选副本 */
    {
        np_dc2_result_t alt = g_dc2_bak;
        scpy_stub(alt.func_name, sizeof(alt.func_name), "sub_401100");
        CHECK(np_dc8_add_candidate(&g_s, &alt, true, "V2 行为等价", 0x2000,
                                   fake_clock, NULL) == NP_DC8_OK);
    }
    CHECK(g_s.ncands == 2);
    CHECK(strcmp(g_s.cands[1].dc5_level, "V2 行为等价") == 0);
    CHECK(g_s.cands[1].dc5_verified == true);
    /* events[0]=INIT, events[1]=第一次 add（未验证候选），events[2]=alt add */
    CHECK(g_s.events[1].kind == NP_DC8_EV_ADD);
    CHECK(strstr(g_s.events[1].detail, "未验证候选") != NULL);
    CHECK(g_s.events[2].kind == NP_DC8_EV_ADD);
    CHECK(strstr(g_s.events[2].detail, "V2 行为等价") != NULL);
}

/* ---------- 逐函数确认/拒绝 + 全确认状态机 ---------- */
static void test_mark(void)
{
    np_dc8_candidate_t before;
    memset(&g_s, 0, sizeof(g_s));
    fixture_init();
    np_dc8_init(&g_s, "sample.bin", fake_clock, NULL);
    CHECK(np_dc8_add_candidate(&g_s, &g_dc2, false, NULL, 0x1000,
                               fake_clock, NULL) == NP_DC8_OK);
    CHECK(np_dc8_add_candidate(&g_s, &g_dc2, false, NULL, 0x1000,
                               fake_clock, NULL) == NP_DC8_ERR_DUP);
    {
        np_dc2_result_t alt = g_dc2_bak;
        scpy_stub(alt.func_name, sizeof(alt.func_name), "sub_401100");
        CHECK(np_dc8_add_candidate(&g_s, &alt, false, NULL, 0x1000,
                                   fake_clock, NULL) == NP_DC8_OK);
    }
    CHECK(np_dc8_all_confirmed(&g_s) == false);
    CHECK(np_dc8_confirmed_count(&g_s) == 0);

    /* 查不到 / 未知状态 */
    CHECK(np_dc8_candidate(&g_s, "nope") == NULL);
    CHECK(np_dc8_candidate(&g_s, g_dc2.func_name) != NULL);
    CHECK(np_dc8_mark(&g_s, "nope", NP_DC8_CONFIRMED, "x",
                      fake_clock, NULL) == NP_DC8_ERR_ARG);
    CHECK(np_dc8_mark(&g_s, g_dc2.func_name, (np_dc8_review_state_t)99, "x",
                      fake_clock, NULL) == NP_DC8_ERR_ARG);

    /* 确认第一个 → REVIEWING */
    CHECK(np_dc8_mark(&g_s, g_dc2.func_name, NP_DC8_CONFIRMED, "已比对 diff",
                      fake_clock, NULL) == NP_DC8_OK);
    CHECK(np_dc8_confirmed_count(&g_s) == 1);
    CHECK(np_dc8_all_confirmed(&g_s) == false);
    CHECK(g_s.doc_state == NP_DC8_DOC_REVIEWING);
    CHECK(g_s.cands[0].state == NP_DC8_CONFIRMED);
    CHECK(strcmp(g_s.cands[0].note, "已比对 diff") == 0);

    /* 拒绝第二个 → 仍 REVIEWING */
    CHECK(np_dc8_mark(&g_s, "sub_401100", NP_DC8_REJECTED, "逻辑不符",
                      fake_clock, NULL) == NP_DC8_OK);
    CHECK(g_s.doc_state == NP_DC8_DOC_REVIEWING);
    CHECK(g_s.cands[1].state == NP_DC8_REJECTED);
    CHECK(np_dc8_confirmed_count(&g_s) == 1);

    /* 退回第二个为 PENDING，再确认 → 全部确认 */
    CHECK(np_dc8_mark(&g_s, "sub_401100", NP_DC8_PENDING, "重新复核",
                      fake_clock, NULL) == NP_DC8_OK);
    CHECK(np_dc8_all_confirmed(&g_s) == false);
    CHECK(np_dc8_mark(&g_s, "sub_401100", NP_DC8_CONFIRMED, "复核通过",
                      fake_clock, NULL) == NP_DC8_OK);
    CHECK(np_dc8_all_confirmed(&g_s) == true);
    CHECK(np_dc8_confirmed_count(&g_s) == 2);
    CHECK(g_s.doc_state == NP_DC8_DOC_CONFIRMED);

    /* 确认后对候选的 code/provenance 不应被 mark 改动 */
    before = g_s.cands[0];
    CHECK(np_dc8_mark(&g_s, g_dc2.func_name, NP_DC8_CONFIRMED, "再次确认",
                      fake_clock, NULL) == NP_DC8_OK);
    CHECK(strcmp(before.code, g_s.cands[0].code) == 0);
    CHECK(strcmp(before.dc5_level, g_s.cands[0].dc5_level) == 0);
    CHECK(before.base_revision == g_s.cands[0].base_revision);
}

/* ---------- promote：仅全确认才进入文本轨 ---------- */
static void test_promote(void)
{
    char text[NP_DC8_MAX_OUT];
    memset(&g_s, 0, sizeof(g_s));
    fixture_init();
    np_dc8_init(&g_s, "sample.bin", fake_clock, NULL);
    CHECK(np_dc8_add_candidate(&g_s, &g_dc2, false, NULL, 0x1000,
                               fake_clock, NULL) == NP_DC8_OK);
    text[0] = 'X';
    CHECK(np_dc8_promote(&g_s, text, sizeof(text), fake_clock, NULL)
          == NP_DC8_ERR_NOT_CONFIRMED);
    CHECK(text[0] == '\0');  /* promote 入口清空输出缓冲，不残留旧数据 */

    CHECK(np_dc8_mark(&g_s, g_dc2.func_name, NP_DC8_REJECTED, "拒绝",
                      fake_clock, NULL) == NP_DC8_OK);
    CHECK(np_dc8_promote(&g_s, text, sizeof(text), fake_clock, NULL)
          == NP_DC8_ERR_NOT_CONFIRMED);

    CHECK(np_dc8_mark(&g_s, g_dc2.func_name, NP_DC8_CONFIRMED, "确认",
                      fake_clock, NULL) == NP_DC8_OK);
    CHECK(np_dc8_promote(&g_s, text, sizeof(text), fake_clock, NULL) == NP_DC8_OK);
    CHECK(g_s.doc_state == NP_DC8_DOC_PROMOTED);
    CHECK(g_s.readonly == false);
    CHECK(strstr(text, g_dc2.func_name) != NULL);
    CHECK(strstr(text, "候选·待确认") != NULL);

    /* promote 后不可再 mark / add / promote */
    CHECK(np_dc8_mark(&g_s, g_dc2.func_name, NP_DC8_PENDING, "x",
                      fake_clock, NULL) == NP_DC8_ERR_STATE);
    CHECK(np_dc8_add_candidate(&g_s, &g_dc2, false, NULL, 0x1000,
                               fake_clock, NULL) == NP_DC8_ERR_STATE);
    CHECK(np_dc8_promote(&g_s, text, sizeof(text), fake_clock, NULL)
          == NP_DC8_ERR_STATE);

    /* 审计记录 promote */
    CHECK(g_s.events[g_s.nevents - 1].kind == NP_DC8_EV_PROMOTE);
    CHECK(strstr(g_s.events[g_s.nevents - 1].detail, "文本轨") != NULL);
}

/* ---------- 渲染 + 诚实边界 ---------- */
static void test_render(void)
{
    char md[NP_DC8_MAX_OUT];
    memset(&g_s, 0, sizeof(g_s));
    fixture_init();
    np_dc8_init(&g_s, "sample.bin", fake_clock, NULL);
    CHECK(np_dc8_add_candidate(&g_s, &g_dc2, false, NULL, 0x1000,
                               fake_clock, NULL) == NP_DC8_OK);
    CHECK(np_dc8_mark(&g_s, g_dc2.func_name, NP_DC8_CONFIRMED, "已比对",
                      fake_clock, NULL) == NP_DC8_OK);
    CHECK(np_dc8_render(&g_s, md, sizeof(md)) > 0);
    CHECK(strstr(md, "DC8 候选源码审查报告") != NULL);
    CHECK(strstr(md, "sample.bin") != NULL);
    CHECK(strstr(md, g_dc2.func_name) != NULL);
    CHECK(strstr(md, "未验证候选") != NULL);
    CHECK(strstr(md, "已比对") != NULL);
    CHECK(strstr(md, "生命周期审计") != NULL);
    CHECK(strstr(md, "逐函数确认") != NULL);
    CHECK(strstr(md, "必须新建 A3 Patch Job") != NULL);
    CHECK(strstr(md, "不执行 diff") != NULL);
    CHECK(np_dc8_render(NULL, md, sizeof(md)) == -1);
    CHECK(np_dc8_render(&g_s, NULL, sizeof(md)) == -1);
}

/* ---------- 只读性：DC2 结果逐字节不变 ---------- */
static void test_readonly(void)
{
    memset(&g_s, 0, sizeof(g_s));
    fixture_init();
    CHECK(memcmp(&g_dc2, &g_dc2_bak, sizeof(g_dc2)) == 0);
    np_dc8_init(&g_s, "sample.bin", fake_clock, NULL);
    CHECK(np_dc8_add_candidate(&g_s, &g_dc2, false, NULL, 0x1000,
                               fake_clock, NULL) == NP_DC8_OK);
    CHECK(np_dc8_mark(&g_s, g_dc2.func_name, NP_DC8_CONFIRMED, "ok",
                      fake_clock, NULL) == NP_DC8_OK);
    CHECK(memcmp(&g_dc2, &g_dc2_bak, sizeof(g_dc2)) == 0);
    CHECK(memcmp(&g_s.cands[0].code, g_dc2.code, sizeof(g_dc2.code)) == 0);
}

/* ---------- 失败路径 ---------- */
static void test_failure(void)
{
    char text[64];
    char guidance[512];
    memset(&g_s, 0, sizeof(g_s));
    CHECK(np_dc8_add_candidate(NULL, &g_dc2, false, NULL, 0, fake_clock, NULL)
          == NP_DC8_ERR_ARG);
    np_dc8_init(&g_s, "x", fake_clock, NULL);
    CHECK(np_dc8_add_candidate(&g_s, NULL, false, NULL, 0, fake_clock, NULL)
          == NP_DC8_ERR_ARG);
    CHECK(np_dc8_mark(NULL, "x", NP_DC8_CONFIRMED, NULL, fake_clock, NULL)
          == NP_DC8_ERR_ARG);
    CHECK(np_dc8_promote(NULL, text, sizeof(text), fake_clock, NULL)
          == NP_DC8_ERR_ARG);
    CHECK(np_dc8_promote(&g_s, NULL, sizeof(text), fake_clock, NULL)
          == NP_DC8_ERR_ARG);
    CHECK(np_dc8_all_confirmed(NULL) == false);
    CHECK(np_dc8_confirmed_count(NULL) == 0);
    CHECK(np_dc8_candidate(NULL, "x") == NULL);
    CHECK(np_dc8_status_name(NP_DC8_ERR_STATE) != NULL);
    CHECK(np_dc8_review_state_name(NP_DC8_REJECTED) != NULL);
    CHECK(np_dc8_doc_state_name(NP_DC8_DOC_PROMOTED) != NULL);
    CHECK(np_dc8_event_name(NP_DC8_EV_WRITE_BLOCKED) != NULL);

    /* 回写门禁：任何状态都返回 PATCH_JOB_REQUIRED，并记审计 */
    {
        int ev = g_s.nevents;
        CHECK(np_dc8_request_binary_write(&g_s, 0x401000, guidance,
                                          sizeof(guidance), fake_clock, NULL)
              == NP_DC8_ERR_PATCH_JOB_REQUIRED);
        CHECK(strstr(guidance, "Patch Job") != NULL);
        CHECK(g_s.nevents == ev + 1);
        CHECK(g_s.events[ev].kind == NP_DC8_EV_WRITE_BLOCKED);
        CHECK(strstr(g_s.events[ev].detail, "0x401000") != NULL);
    }
    CHECK(np_dc8_request_binary_write(NULL, 0, guidance, sizeof(guidance),
                                      fake_clock, NULL) == NP_DC8_ERR_ARG);
}

int main(void)
{
    test_open_readonly();
    test_add();
    test_mark();
    test_promote();
    test_render();
    test_readonly();
    test_failure();
    printf("DC8 review: %d assertions passed\n", g_assertions);
    return 0;
}
