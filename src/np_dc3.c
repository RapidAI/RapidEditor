/* np_dc3.c — DC3: 类型与函数签名推断（实现）.
 * 纯 C99、UI-free；纯文本启发式，逐条带证据与置信度，不写符号表。
 */
#include "np_dc3.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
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

const char *np_dc3_status_name(np_dc3_status_t s)
{
    switch (s) {
    case NP_DC3_OK: return "OK";
    case NP_DC3_ERR_ARG: return "ARG";
    case NP_DC3_ERR_NOFUNC: return "NOFUNC";
    case NP_DC3_ERR_FULL: return "FULL";
    }
    return "?";
}

const char *np_dc3_type_name(np_dc3_type_t t)
{
    switch (t) {
    case NP_DC3_TY_UNKNOWN:  return "unknown";
    case NP_DC3_TY_VOID:     return "void";
    case NP_DC3_TY_INT:      return "int";
    case NP_DC3_TY_UINT:     return "unsigned int";
    case NP_DC3_TY_PTR:      return "void *";
    case NP_DC3_TY_CHARPTR:  return "char *";
    case NP_DC3_TY_SIZE_T:   return "size_t";
    case NP_DC3_TY_BOOL:     return "bool";
    case NP_DC3_TY_STRUCT:   return "struct candidate";
    case NP_DC3_TY_ENUM:     return "enum candidate";
    }
    return "?";
}

const char *np_dc3_evidence_kind_name(np_dc3_evidence_kind_t k)
{
    switch (k) {
    case NP_DC3_EV_RET_REG:     return "返回值寄存器";
    case NP_DC3_EV_ARG_REG:     return "参数寄存器宽度";
    case NP_DC3_EV_STR_REF:     return "字符串引用";
    case NP_DC3_EV_STACK_SLOT:  return "连续栈槽";
    case NP_DC3_EV_CMP_CONST:   return "cmp 离散常量";
    case NP_DC3_EV_CALL_SITE:   return "调用点";
    }
    return "?";
}

/* ---------- 文本启发式辅助 ---------- */
/* 寄存器名作为独立 token 出现（要求两侧非字母数字/下划线）。 */
static bool has_reg(const char *text, const char *reg)
{
    size_t n = strlen(reg);
    const char *p = text;
    if (!text || !reg) return false;
    while ((p = strstr(p, reg)) != NULL) {
        bool left_ok = (p == text) || !(isalnum((unsigned char)p[-1]) || p[-1] == '_');
        char rc = p[n];
        bool right_ok = (rc == '\0') || !(isalnum((unsigned char)rc) || rc == '_');
        if (left_ok && right_ok) return true;
        p += n;
    }
    return false;
}

/* 提取 [rbp-0xNN] / [rbp - 0xNN] / -0xNN(%rbp) 形式的栈偏移绝对值。
 * 找到返回 true（abs_off 为偏移绝对值），否则 false。 */
static bool stack_slot_off(const char *text, unsigned long *abs_off)
{
    const char *p;
    char *end;
    unsigned long long v;
    p = strstr(text, "rbp");
    if (!p) return false;
    /* Intel: [rbp-0x18] 或 [rbp - 0x18] */
    {
        const char *q = p + 3;
        while (*q && isspace((unsigned char)*q)) q++;
        if (*q == '-' || *q == '+') {
            q++;
            while (*q && isspace((unsigned char)*q)) q++;
            if (*q == '0' && (q[1] == 'x' || q[1] == 'X')) {
                v = strtoull(q + 2, &end, 16);
                if (end > q + 2 && isxdigit((unsigned char)end[-1])) {
                    *abs_off = (unsigned long)v;
                    return true;
                }
            }
        }
    }
    /* AT&T: -0x18(%rbp) */
    p = text;
    while ((p = strstr(p, "(%rbp)")) != NULL) {
        const char *q = p;
        while (q > text && isspace((unsigned char)q[-1])) q--;
        if (q > text && q[-1] == 'x') {
            const char *s = q - 2;
            while (s > text && isxdigit((unsigned char)s[-1])) s--;
            if (s > text && s[-1] == '-') {
                v = strtoull(s, &end, 16);
                if (end > s) { *abs_off = (unsigned long)v; return true; }
            }
        }
        p += 6;
    }
    return false;
}

/* 提取 cmp 之后的立即数（0x.. 或十进制），返回是否成功。 */
static bool cmp_immediate(const char *text, unsigned long *imm)
{
    const char *p = text;
    while (*p && isspace((unsigned char)*p)) p++;
    if (strncmp(p, "cmp", 3) != 0) return false;
    p += 3;
    /* 跳到操作数区：找第一个 ',' 之后（Intel cmp reg, imm）或之前（AT&T cmp imm, reg） */
    {
        const char *comma = strchr(p, ',');
        const char *q = comma ? comma + 1 : p;
        while (*q && isspace((unsigned char)*q)) q++;
        if (*q == '0' && (q[1] == 'x' || q[1] == 'X')) {
            char *end;
            unsigned long long v = strtoull(q + 2, &end, 16);
            if (end > q + 2) { *imm = (unsigned long)v; return true; }
        } else if (isdigit((unsigned char)*q)) {
            char *end;
            unsigned long v = strtoul(q, &end, 10);
            if (end > q) { *imm = v; return true; }
        }
    }
    return false;
}

/* 添加一条推断（容量守卫）。返回下标，-1 满。 */
static int add_infer(np_dc3_result_t *r, np_dc3_type_t type,
                     const char *subject, const char *type_expr, int conf)
{
    np_dc3_infer_t *in;
    if (r->ninfers >= NP_DC3_MAX_INFERS) return -1;
    in = &r->infers[r->ninfers++];
    memset(in, 0, sizeof(*in));
    in->type = type;
    in->conf = conf > 100 ? 100 : (conf < 0 ? 0 : conf);
    in->candidate = true;
    in->in_symbol_table = false;   /* 恒 false：未确认不写入符号表 */
    fscpy(in->subject, sizeof(in->subject), subject);
    fscpy(in->type_expr, sizeof(in->type_expr), type_expr);
    return r->ninfers - 1;
}

/* 给推断追加一条证据（容量守卫）。 */
static void add_ev(np_dc3_infer_t *in, np_dc3_evidence_kind_t kind,
                   const np_disasm_insn_t *ins)
{
    np_dc3_evidence_t *ev;
    if (!in || in->nevidence >= NP_DC3_MAX_EVID || !ins) return;
    ev = &in->ev[in->nevidence++];
    memset(ev, 0, sizeof(*ev));
    ev->kind = kind;
    ev->offset = ins->offset;
    ev->addr = ins->addr;
    fscpy(ev->text, sizeof(ev->text), ins->text);
}

/* 64/32 位参数寄存器表（SysV 顺序 + Win64 常用；并集取宽提示）。 */
static const char *ARG64[] = { "rdi", "rsi", "rdx", "rcx", "r8", "r9" };
static const char *ARG32[] = { "edi", "esi", "edx", "ecx", "r8d", "r9d" };
#define NARG 6

/* ---------- 主推断 ---------- */
np_dc3_status_t np_dc3_infer(const np_disasm_insn_t *insns, size_t n,
                             const np_cfg_graph_t *g, int func_index,
                             const np_dc_result_t *dc, const char *source,
                             np_dc3_result_t *out)
{
    size_t start = 0, end;
    size_t i, k;
    int arg_conf[NARG];
    np_dc3_type_t arg_ty[NARG];
    const np_disasm_insn_t *arg_ins[NARG];
    unsigned long stack_slots[16];
    int nslots = 0;
    unsigned long cmp_vals[16];
    int ncmp = 0;
    int ret_idx = -1;
    np_dc3_type_t ret_ty = NP_DC3_TY_VOID;
    const np_disasm_insn_t *ret_ins = NULL;
    char subj[128];

    if (!insns || !out || n == 0) return NP_DC3_ERR_ARG;
    memset(out, 0, sizeof(*out));

    if (g && func_index >= 0 && func_index < g->nfuncs) {
        start = g->funcs[func_index].start_insn;
        end = g->funcs[func_index].end_insn;
        if (start >= n) return NP_DC3_ERR_NOFUNC;
        if (end >= n) end = n - 1;
        if (end < start) return NP_DC3_ERR_NOFUNC;
        fscpy(out->func_name, sizeof(out->func_name), g->funcs[func_index].name);
        out->func_addr = g->funcs[func_index].start_addr;
    } else {
        end = n - 1;
        fscpy(out->func_name, sizeof(out->func_name), "sub_unknown");
        out->func_addr = insns[0].addr;
    }
    if (dc) {
        if (!out->func_name[0]) fscpy(out->func_name, sizeof(out->func_name), dc->func_name);
        if (!out->func_addr) out->func_addr = dc->func_addr;
    }
    fscpy(out->source, sizeof(out->source), source ? source : (dc ? dc->source : ""));

    for (k = 0; k < NARG; k++) {
        arg_conf[k] = 0;
        arg_ty[k] = NP_DC3_TY_UNKNOWN;
        arg_ins[k] = NULL;
    }

    /* 单遍扫描：收集参数寄存器写、返回值寄存器、栈槽、cmp 常量。 */
    for (i = start; i <= end; i++) {
        const char *txt = insns[i].text;
        int is_ret = 0;
        /* 返回指令优先级标记（ret / retq / iret / hlt / ud2） */
        {
            const char *p = txt;
            while (*p && isspace((unsigned char)*p)) p++;
            if (strncmp(p, "ret", 3) == 0 || strncmp(p, "iret", 4) == 0 ||
                strncmp(p, "hlt", 3) == 0 || strncmp(p, "ud2", 3) == 0) is_ret = 1;
        }
        if (is_ret) {
            if (ret_idx < 0) { ret_idx = (int)i; }
            continue;
        }

        /* 返回值寄存器使用：eax/ax/al → int；rax → 指针/size_t。 */
        if (has_reg(txt, "eax") || has_reg(txt, "ax") || has_reg(txt, "al")) {
            if (ret_ty == NP_DC3_TY_VOID) { ret_ty = NP_DC3_TY_INT; ret_ins = &insns[i]; }
        } else if (has_reg(txt, "rax")) {
            if (ret_ty == NP_DC3_TY_VOID) { ret_ty = NP_DC3_TY_PTR; ret_ins = &insns[i]; }
        }

        /* 参数寄存器：64 位名优先表示指针，32 位名表示整型。 */
        for (k = 0; k < NARG; k++) {
            bool w64 = has_reg(txt, ARG64[k]);
            bool w32 = has_reg(txt, ARG32[k]);
            np_dc3_type_t ty = NP_DC3_TY_UNKNOWN;
            int conf = 0;
            if (w64 && !w32) { ty = NP_DC3_TY_PTR; conf = 58; }
            else if (w32) { ty = NP_DC3_TY_INT; conf = 62; }
            if (ty != NP_DC3_TY_UNKNOWN && conf > arg_conf[k]) {
                arg_conf[k] = conf;
                arg_ty[k] = ty;
                arg_ins[k] = &insns[i];
            }
        }

        /* rip 相对字符串引用：把 rip 地址加载到参数寄存器 → char *。 */
        if (strstr(txt, "rip") && (strstr(txt, "lea") || strstr(txt, "mov"))) {
            for (k = 0; k < NARG; k++) {
                if (has_reg(txt, ARG64[k]) && arg_conf[k] < 70) {
                    arg_conf[k] = 70;
                    arg_ty[k] = NP_DC3_TY_CHARPTR;
                    arg_ins[k] = &insns[i];
                }
            }
        }

        /* 栈槽偏移（去重，用于 struct 候选） */
        {
            unsigned long off;
            if (stack_slot_off(txt, &off) && nslots < 16) {
                int dup = 0, j;
                for (j = 0; j < nslots; j++) if (stack_slots[j] == off) { dup = 1; break; }
                if (!dup) stack_slots[nslots++] = off;
            }
        }

        /* cmp 离散小常量（<=0xff，用于 enum 候选） */
        {
            unsigned long imm;
            if (cmp_immediate(txt, &imm) && imm <= 0xff && ncmp < 16) {
                int dup = 0, j;
                for (j = 0; j < ncmp; j++) if (cmp_vals[j] == imm) { dup = 1; break; }
                if (!dup) cmp_vals[ncmp++] = imm;
            }
        }
    }

    /* 生成返回类型推断（含 void 的保守结论）。 */
    out->ret_type = ret_ty;
    {
        int rc = (ret_ty == NP_DC3_TY_VOID) ? 55 : 70;
        snprintf(subj, sizeof(subj), "return");
        int ri = add_infer(out, ret_ty, subj, np_dc3_type_name(ret_ty), rc);
        if (ri >= 0 && ret_ins) add_ev(&out->infers[ri], NP_DC3_EV_RET_REG, ret_ins);
    }

    /* 生成参数推断（仅纳入有证据的寄存器，最多 6 个）。 */
    for (k = 0; k < NARG; k++) {
        if (arg_conf[k] <= 0 || arg_ty[k] == NP_DC3_TY_UNKNOWN) continue;
        snprintf(subj, sizeof(subj), "arg%zu", k);
        int ai = add_infer(out, arg_ty[k], subj, np_dc3_type_name(arg_ty[k]), arg_conf[k]);
        if (ai >= 0 && arg_ins[k])
            add_ev(&out->infers[ai],
                   arg_ty[k] == NP_DC3_TY_CHARPTR ? NP_DC3_EV_STR_REF : NP_DC3_EV_ARG_REG,
                   arg_ins[k]);
        out->nparams++;
    }

    /* struct 候选：>=3 个不同栈槽。 */
    if (nslots >= 3) {
        snprintf(subj, sizeof(subj), "frame slots (%d)", nslots);
        int si = add_infer(out, NP_DC3_TY_STRUCT, subj,
                           "struct candidate (未确认，不写符号表)", 45);
        if (si >= 0) {
            for (i = start; i <= end && out->infers[si].nevidence < NP_DC3_MAX_EVID; i++) {
                unsigned long off;
                if (stack_slot_off(insns[i].text, &off))
                    add_ev(&out->infers[si], NP_DC3_EV_STACK_SLOT, &insns[i]);
            }
        }
    }

    /* enum 候选：>=3 个不同离散小常量。 */
    if (ncmp >= 3) {
        int ei = add_infer(out, NP_DC3_TY_ENUM, "cmp constants",
                           "enum candidate (未确认，不写符号表)", 42);
        if (ei >= 0) {
            for (i = start; i <= end && out->infers[ei].nevidence < NP_DC3_MAX_EVID; i++) {
                unsigned long imm;
                if (cmp_immediate(insns[i].text, &imm) && imm <= 0xff)
                    add_ev(&out->infers[ei], NP_DC3_EV_CMP_CONST, &insns[i]);
            }
        }
    }

    /* 候选签名（仅提示，非事实）。 */
    {
        size_t pos = 0;
        int wrote = snprintf(out->signature + pos, sizeof(out->signature) - pos,
                             "%s %s(", np_dc3_type_name(ret_ty), out->func_name);
        if (wrote > 0) pos += (size_t)wrote;
        if (pos >= sizeof(out->signature)) pos = sizeof(out->signature) - 1;
        if (out->nparams == 0) {
            if (pos + 5 < sizeof(out->signature)) { memcpy(out->signature + pos, "void", 4); pos += 4; }
        } else {
            int printed = 0;
            for (k = 0; k < NARG; k++) {
                if (arg_conf[k] <= 0 || arg_ty[k] == NP_DC3_TY_UNKNOWN) continue;
                if (printed++) {
                    if (pos + 2 < sizeof(out->signature)) { out->signature[pos++] = ','; out->signature[pos++] = ' '; }
                }
                if (pos < sizeof(out->signature) - 1)
                    wrote = snprintf(out->signature + pos, sizeof(out->signature) - pos,
                                     "%s arg%zu", np_dc3_type_name(arg_ty[k]), k);
                else wrote = 0;
                if (wrote > 0) pos += (size_t)wrote;
                if (pos >= sizeof(out->signature)) { pos = sizeof(out->signature) - 1; break; }
            }
        }
        if (pos < sizeof(out->signature) - 1) { out->signature[pos++] = ')'; out->signature[pos] = '\0'; }
    }

    return NP_DC3_OK;
}

/* ---------- 查询 ---------- */
int np_dc3_infer_for_offset(const np_dc3_result_t *r, size_t offset)
{
    int i, j;
    if (!r) return -1;
    for (i = 0; i < r->ninfers; i++)
        for (j = 0; j < r->infers[i].nevidence; j++)
            if (r->infers[i].ev[j].offset == offset) return i;
    return -1;
}

/* ---------- 渲染 ---------- */
int np_dc3_render(const np_dc3_result_t *r, char *out, size_t cap)
{
    size_t u = 0;
    int i, j;
    if (!r || !out || cap < 128) return -1;
    if (!appendf(out, cap, &u, "# 类型与函数签名推断 · %s\n\n", r->func_name)) return -1;
    if (!appendf(out, cap, &u,
        "- 来源：%s @0x%llx\n"
        "- 候选签名：%s\n"
        "- 参数 %d · 返回 %s · 推断 %d 条\n\n",
        r->source, (unsigned long long)r->func_addr,
        r->signature[0] ? r->signature : "(unknown)",
        r->nparams, np_dc3_type_name(r->ret_type), r->ninfers)) return -1;
    for (i = 0; i < r->ninfers; i++) {
        const np_dc3_infer_t *in = &r->infers[i];
        if (!appendf(out, cap, &u,
            "## %s : %s — 置信度 %d/100 · 候选·待确认\n\n",
            in->subject, in->type_expr, in->conf)) return -1;
        for (j = 0; j < in->nevidence; j++) {
            const np_dc3_evidence_t *ev = &in->ev[j];
            if (ev->offset == (size_t)-1) {
                if (!appendf(out, cap, &u, "  - [%s] @0x%llx | %s\n",
                    np_dc3_evidence_kind_name(ev->kind),
                    (unsigned long long)ev->addr, ev->text)) return -1;
            } else if (!appendf(out, cap, &u, "  - [%s] 0x%llx @0x%llx | %s\n",
                    np_dc3_evidence_kind_name(ev->kind),
                    (unsigned long long)ev->offset,
                    (unsigned long long)ev->addr, ev->text)) return -1;
        }
        if (!appendf(out, cap, &u, "\n")) return -1;
    }
    if (!appendf(out, cap, &u,
        "> 全部为启发式候选推断，未写入符号表；未经 DC5 等价验证不得标为已确认。\n"))
        return -1;
    return (int)u;
}
