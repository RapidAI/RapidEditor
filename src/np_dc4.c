/* np_dc4.c — DC4: 控制流到高级结构还原（实现）.
 * 纯 C99、UI-free；基于 R3 CFG 边做保守模式识别，逐结构带锚点与置信度。
 */
#include "np_dc4.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* ---------- 工具 ---------- */
static void fscpy(char *dst, size_t cap, const char *src)
{
    size_t i = 0;
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    while (i + 1 < cap && src[i]) { dst[i] = src[i]; i++; }
    dst[i] = '\0';
}

static bool appendf(char *out, size_t cap, size_t *used, const char *fmt, ...)
{
    va_list ap;
    int n;
    if (*used >= cap) return false;
    va_start(ap, fmt);
    n = vsnprintf(out + *used, cap - *used, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= cap - *used) return false;
    *used += (size_t)n;
    return true;
}

const char *np_dc4_status_name(np_dc4_status_t s)
{
    switch (s) {
    case NP_DC4_OK: return "OK";
    case NP_DC4_ERR_ARG: return "ARG";
    case NP_DC4_ERR_NOCFG: return "NOCFG";
    case NP_DC4_ERR_NOFUNC: return "NOFUNC";
    case NP_DC4_ERR_FULL: return "FULL";
    }
    return "?";
}

const char *np_dc4_struct_kind_name(np_dc4_struct_kind_t k)
{
    switch (k) {
    case NP_DC4_S_SEQ: return "sequence";
    case NP_DC4_S_IF: return "if";
    case NP_DC4_S_IFELSE: return "if-else";
    case NP_DC4_S_WHILE: return "while";
    case NP_DC4_S_DOWHILE: return "do-while";
    case NP_DC4_S_FOR: return "for";
    case NP_DC4_S_SWITCH: return "switch";
    }
    return "?";
}

/* ---------- CFG 查询 ---------- */
static const np_cfg_block_t *block_by_id(const np_cfg_graph_t *g, size_t id)
{
    int i;
    if (!g || id == (size_t)-1) return NULL;
    for (i = 0; i < g->nblocks; i++) if (g->blocks[i].id == id) return &g->blocks[i];
    return NULL;
}

static bool block_in_func(const np_cfg_block_t *b, int func_index)
{
    if (!b) return false;
    return func_index < 0 || b->func_index == func_index;
}

/* 某块作为 from 的边计数（按 kind 分类）。 */
typedef struct {
    int fall;
    int jcc;
    int jmp;
    int call;
    int ret;
    size_t jcc_targets[16];
    int njcc_targets;
} out_edges_t;

static out_edges_t collect_out(const np_cfg_graph_t *g, size_t block_id)
{
    out_edges_t oe;
    int i;
    memset(&oe, 0, sizeof(oe));
    for (i = 0; i < g->nedges; i++) {
        const np_cfg_edge_t *e = &g->edges[i];
        if (e->from != block_id) continue;
        switch (e->kind) {
        case NP_CFG_E_FALLTHROUGH: oe.fall++; break;
        case NP_CFG_E_JCC_TAKEN:
            oe.jcc++;
            if (e->to != (size_t)-1 && oe.njcc_targets < 16) {
                int dup = 0, j;
                for (j = 0; j < oe.njcc_targets; j++)
                    if (oe.jcc_targets[j] == e->to) { dup = 1; break; }
                if (!dup) oe.jcc_targets[oe.njcc_targets++] = e->to;
            }
            break;
        case NP_CFG_E_JMP: oe.jmp++; break;
        case NP_CFG_E_CALL: oe.call++; break;
        case NP_CFG_E_RET: oe.ret++; break;
        }
    }
    return oe;
}

/* 是否存在 to 块编号 <= from 块编号的回边（from 内部）。 */
static bool has_back_edge(const np_cfg_graph_t *g, size_t from, size_t *to_out)
{
    int i;
    for (i = 0; i < g->nedges; i++) {
        const np_cfg_edge_t *e = &g->edges[i];
        if (e->from == from && e->to != (size_t)-1 && e->to <= from) {
            if (to_out) *to_out = e->to;
            return true;
        }
    }
    return false;
}

/* 判断块（或其指令文本）里是否出现递增/递减助记符（for 的弱证据）。 */
static bool has_increment(const np_cfg_graph_t *g, size_t block_id,
                          const np_disasm_insn_t *insns, size_t n)
{
    const np_cfg_block_t *b = block_by_id(g, block_id);
    size_t i;
    if (!b || !insns) return false;
    for (i = b->start_insn; i <= b->end_insn && i < n; i++) {
        const char *p = insns[i].text;
        while (*p && (*p == ' ' || *p == '\t')) p++;
        if (strncmp(p, "add", 3) == 0 || strncmp(p, "sub", 3) == 0 ||
            strncmp(p, "inc", 3) == 0 || strncmp(p, "dec", 3) == 0) return true;
    }
    return false;
}

/* ---------- 锚点构造 ---------- */
static np_dc4_anchor_t make_anchor(const np_cfg_graph_t *g, size_t block_id,
                                   const np_disasm_insn_t *insns, size_t n,
                                   bool at_start)
{
    np_dc4_anchor_t a;
    const np_cfg_block_t *b;
    memset(&a, 0, sizeof(a));
    a.block_id = (size_t)-1;
    a.insn = (size_t)-1;
    a.offset = (size_t)-1;
    a.addr = 0;
    b = block_by_id(g, block_id);
    if (!b) return a;
    a.block_id = b->id;
    a.insn = at_start ? b->start_insn : b->end_insn;
    a.addr = at_start ? b->start_addr : b->end_addr;
    if (insns && a.insn < n) a.offset = insns[a.insn].offset;
    return a;
}

/* ---------- 添加结构 ---------- */
static int add_struct(np_dc4_result_t *r, np_dc4_struct_kind_t kind,
                      const char *subject, const char *pseudo, int conf,
                      np_dc4_anchor_t head, np_dc4_anchor_t body,
                      np_dc4_anchor_t tail, int nblocks, int nedges)
{
    np_dc4_struct_t *s;
    if (r->nstructs >= NP_DC4_MAX_STRUCTS) return -1;
    s = &r->structs[r->nstructs++];
    memset(s, 0, sizeof(*s));
    s->kind = kind;
    s->conf = conf > 100 ? 100 : (conf < 0 ? 0 : conf);
    s->candidate = true;
    s->head = head;
    s->body = body;
    s->tail = tail;
    s->nblocks = nblocks;
    s->nedges = nedges;
    fscpy(s->subject, sizeof(s->subject), subject);
    fscpy(s->pseudo, sizeof(s->pseudo), pseudo);
    return r->nstructs - 1;
}

/* ---------- 主还原 ---------- */
np_dc4_status_t np_dc4_restore(const np_cfg_graph_t *g, int func_index,
                               const np_disasm_insn_t *insns, size_t n,
                               const char *source, np_dc4_result_t *out)
{
    int i;
    if (!g || !out) return NP_DC4_ERR_ARG;
    if (g->nblocks <= 0) return NP_DC4_ERR_NOCFG;
    memset(out, 0, sizeof(*out));
    fscpy(out->source, sizeof(out->source), source ? source : "");
    if (func_index >= 0 && func_index < g->nfuncs) {
        fscpy(out->func_name, sizeof(out->func_name), g->funcs[func_index].name);
        out->func_addr = g->funcs[func_index].start_addr;
    } else {
        fscpy(out->func_name, sizeof(out->func_name), "sub_unknown");
        out->func_addr = g->blocks[0].start_addr;
    }

    for (i = 0; i < g->nblocks; i++) {
        const np_cfg_block_t *b = &g->blocks[i];
        out_edges_t oe;
        np_dc4_anchor_t head, body, tail;
        int fedges;
        if (!block_in_func(b, func_index)) continue;
        if (out->nstructs >= NP_DC4_MAX_STRUCTS) return NP_DC4_ERR_FULL;

        head = make_anchor(g, b->id, insns, n, true);
        memset(&body, 0, sizeof(body)); body.block_id = (size_t)-1; body.insn = (size_t)-1; body.offset = (size_t)-1;
        memset(&tail, 0, sizeof(tail)); tail.block_id = (size_t)-1; tail.insn = (size_t)-1; tail.offset = (size_t)-1;
        oe = collect_out(g, b->id);
        fedges = oe.fall + oe.jcc + oe.jmp + oe.call + oe.ret;

        /* switch：单块 >=3 条不同目标的 JCC_TAKEN 边。 */
        if (oe.njcc_targets >= 3) {
            char pseudo[NP_DC4_MAX_PSEUDO];
            snprintf(pseudo, sizeof(pseudo), "switch (x) { /* %d 个候选分支 */ }",
                     oe.njcc_targets);
            body = make_anchor(g, oe.jcc_targets[0], insns, n, true);
            add_struct(out, NP_DC4_S_SWITCH, b->label, pseudo, 60,
                       head, body, tail, oe.njcc_targets, fedges);
            continue;
        }

        /* if / if-else：条件块有 JCC_TAKEN + FALLTHROUGH。 */
        if (oe.jcc >= 1 && oe.fall >= 1 && oe.jcc_targets[0] != (size_t)-1) {
            size_t then_blk = oe.jcc_targets[0];
            char pseudo[NP_DC4_MAX_PSEUDO];
            int same_target = 0;
            int j;
            /* 找 fallthrough 目标（第一条 FALLTHROUGH 边） */
            size_t else_blk = (size_t)-1;
            for (j = 0; j < g->nedges; j++) {
                const np_cfg_edge_t *e = &g->edges[j];
                if (e->from == b->id && e->kind == NP_CFG_E_FALLTHROUGH) {
                    else_blk = e->to; break;
                }
            }
            if (else_blk != (size_t)-1 && else_blk == then_blk) same_target = 1;
            body = make_anchor(g, then_blk, insns, n, true);
            tail = make_anchor(g, else_blk, insns, n, true);
            if (!same_target && else_blk != (size_t)-1) {
                snprintf(pseudo, sizeof(pseudo), "if (cond) { /* B%zu */ } else { /* B%zu */ }",
                         body.block_id, tail.block_id);
                add_struct(out, NP_DC4_S_IFELSE, b->label, pseudo, 66,
                           head, body, tail, 3, fedges);
            } else {
                snprintf(pseudo, sizeof(pseudo), "if (cond) { /* B%zu */ }",
                         body.block_id);
                add_struct(out, NP_DC4_S_IF, b->label, pseudo, 62,
                           head, body, tail, 2, fedges);
            }
            continue;
        }

        /* 回边结构：块存在 to<=from 的回边。 */
        {
            size_t loop_head = (size_t)-1;
            if (has_back_edge(g, b->id, &loop_head)) {
                out_edges_t he = collect_out(g, loop_head);
                char pseudo[NP_DC4_MAX_PSEUDO];
                head = make_anchor(g, loop_head, insns, n, true);
                body = make_anchor(g, b->id, insns, n, true);
                if (he.jcc >= 1 && has_increment(g, b->id, insns, n)) {
                    snprintf(pseudo, sizeof(pseudo),
                             "for (init; cond; incr) { /* B%zu → B%zu */ }",
                             head.block_id, body.block_id);
                    add_struct(out, NP_DC4_S_FOR, b->label, pseudo, 52,
                               head, body, tail, 2, fedges);
                } else if (he.jcc >= 1 && oe.fall == 0) {
                    snprintf(pseudo, sizeof(pseudo),
                             "do { /* B%zu */ } while (cond)",
                             body.block_id);
                    add_struct(out, NP_DC4_S_DOWHILE, b->label, pseudo, 50,
                               head, body, tail, 2, fedges);
                } else {
                    snprintf(pseudo, sizeof(pseudo),
                             "while (cond) { /* B%zu */ }",
                             body.block_id);
                    add_struct(out, NP_DC4_S_WHILE, b->label, pseudo, 55,
                               head, body, tail, 2, fedges);
                }
                continue;
            }
        }

        /* 保守兜底：无高级结构证据的顺序块。 */
        {
            char pseudo[NP_DC4_MAX_PSEUDO];
            snprintf(pseudo, sizeof(pseudo), "/* 顺序块 B%zu：未识别分支结构 */",
                     b->id);
            add_struct(out, NP_DC4_S_SEQ, b->label, pseudo, 40,
                       head, body, tail, 1, fedges);
        }
    }
    return NP_DC4_OK;
}

/* ---------- 查询 ---------- */
int np_dc4_struct_for_offset(const np_dc4_result_t *r, size_t offset)
{
    int i;
    if (!r || offset == (size_t)-1) return -1;
    for (i = 0; i < r->nstructs; i++) {
        const np_dc4_struct_t *s = &r->structs[i];
        if ((s->head.offset != (size_t)-1 && s->head.offset == offset) ||
            (s->body.offset != (size_t)-1 && s->body.offset == offset) ||
            (s->tail.offset != (size_t)-1 && s->tail.offset == offset)) return i;
    }
    return -1;
}

/* ---------- 渲染 ---------- */
int np_dc4_render(const np_dc4_result_t *r, char *out, size_t cap)
{
    size_t u = 0;
    int i;
    if (!r || !out || cap < 128) return -1;
    if (!appendf(out, cap, &u, "# 控制流高级结构还原 · %s\n\n", r->func_name)) return -1;
    if (!appendf(out, cap, &u,
        "- 来源：%s @0x%llx · 候选结构 %d 个\n\n",
        r->source, (unsigned long long)r->func_addr, r->nstructs)) return -1;
    for (i = 0; i < r->nstructs; i++) {
        const np_dc4_struct_t *s = &r->structs[i];
        if (!appendf(out, cap, &u,
            "## %s : %s — 置信度 %d/100 · 候选·待确认\n\n",
            s->subject, np_dc4_struct_kind_name(s->kind), s->conf)) return -1;
        if (!appendf(out, cap, &u, "```\n%s\n```\n\n", s->pseudo)) return -1;
        if (!appendf(out, cap, &u,
            "- 头：B%zu @0x%llx (offset 0x%llx)\n"
            "- 体：B%zu @0x%llx (offset 0x%llx)\n"
            "- 尾：B%zu @0x%llx (offset 0x%llx)\n"
            "- 证据：%d 块 / %d 边\n\n",
            s->head.block_id, (unsigned long long)s->head.addr,
            (unsigned long long)s->head.offset,
            s->body.block_id, (unsigned long long)s->body.addr,
            (unsigned long long)s->body.offset,
            s->tail.block_id, (unsigned long long)s->tail.addr,
            (unsigned long long)s->tail.offset,
            s->nblocks, s->nedges)) return -1;
    }
    if (!appendf(out, cap, &u,
        "> 全部为启发式候选，可回跳到基本块与指令 offset；未经 DC5 等价验证不得标为已还原。\n"))
        return -1;
    return (int)u;
}
