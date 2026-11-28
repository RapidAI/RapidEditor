/* np_dc5.c — DC5: V0–V3 分级等价验证门面（实现）.
 * 纯 C99、UI-free；复用 np_deq 做 fail-closed 决策，自身只做上下文/解析/渲染。
 */
#include "np_dc5.h"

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

const char *np_dc5_status_name(np_dc5_status_t s)
{
    switch (s) {
    case NP_DC5_OK: return "OK";
    case NP_DC5_ERR_ARG: return "ARG";
    case NP_DC5_ERR_FULL: return "FULL";
    case NP_DC5_ERR_PARSE: return "PARSE";
    }
    return "?";
}

/* 从 DC2 code 中提取函数签名行（按函数名定位；DC2 无独立签名字段）。
 * 直接在 code 中查找 func_name，取其所在行；失败时回退为 func_name + "(...)"。 */
static void extract_signature(const np_dc2_result_t *dc2, char *out, size_t cap)
{
    const char *hit;
    out[0] = '\0';
    if (!dc2) return;
    hit = dc2->code;
    while ((hit = strstr(hit, dc2->func_name)) != NULL) {
        const char *line_start = hit, *line_end, *q;
        while (line_start > dc2->code && line_start[-1] != '\n') line_start--;
        line_end = strchr(hit, '\n');
        if (!line_end) line_end = hit + strlen(hit);
        q = line_start;
        while (*q == ' ' || *q == '\t') q++;
        /* 跳过 // 注释行；签名行须含 ASCII '(' */
        if (q[0] == '/' && q[1] == '/') { hit = line_end; continue; }
        {
            const char *paren_hit = memchr(line_start, '(', (size_t)(line_end - line_start));
            if (paren_hit) {
                size_t n = (size_t)(line_end - line_start);
                if (n && line_end[-1] == '\r') n--;
                if (n >= cap) n = cap - 1;
                if (n > 0) { memcpy(out, line_start, n); out[n] = '\0'; }
                break;
            }
        }
        hit = line_end;
    }
    if (!out[0]) snprintf(out, cap, "%s(...)", dc2->func_name);
}

/* ---------- 上下文包 ---------- */
int np_dc5_build_context(const np_dc_result_t *dc, const np_dc2_result_t *dc2,
                         np_deq_level_t required, char *out, size_t cap)
{
    size_t u = 0;
    int i;
    if (!dc || !out || cap < 256) return -1;
    if (required < NP_DEQ_V0_REASSEMBLY || required > NP_DEQ_V3_HUMAN) return -1;

    if (!appendf(out, cap, &u,
        "【DC5 分级等价验证 · 候选·未验证】\n"
        "来源：%s · 函数：%s @0x%llx · 要求级别：%s\n"
        "验证在隔离环境由注入器执行；本上下文不含二进制内容、不在本机执行样本。\n\n",
        dc->source, dc->func_name, (unsigned long long)dc->func_addr,
        np_deq_level_name(required))) return -1;

    if (!appendf(out, cap, &u,
        "【V0–V3 分级】（结果为级别，不是二元通过）\n"
        "V0 重汇编比对字节 · V1 重编译比对指令/CFG · "
        "V2 隔离模拟差分行为 · V3 人工审查+缺口\n\n")) return -1;

    if (!appendf(out, cap, &u, "【原始指令伪代码（DC1 · 逐行 offset/addr）】\n")) return -1;
    for (i = 0; i < dc->nlines; i++) {
        const np_dc_line_t *ln = &dc->lines[i];
        if (!appendf(out, cap, &u, "L%d @0x%llx @off:0x%llx | %s\n",
            ln->line_no, (unsigned long long)ln->addr,
            (unsigned long long)ln->offset, ln->text)) return -1;
    }

    if (dc2) {
        if (!appendf(out, cap, &u,
            "\n【候选源码（DC2 · %s · %s · 候选·待确认）】\n",
            np_dc2_lang_name(dc2->lang),
            dc2->from_ai ? "AI 后端" : "内置模板")) return -1;
        for (i = 0; i < dc2->nlines; i++) {
            const np_dc2_line_t *ln = &dc2->lines[i];
            if (!appendf(out, cap, &u, "L%d @0x%llx @off:0x%llx | %s\n",
                ln->line_no, (unsigned long long)ln->addr,
                (unsigned long long)ln->offset, ln->text)) return -1;
        }
    } else {
        if (!appendf(out, cap, &u, "\n【候选源码】未提供 DC2 候选\n")) return -1;
    }

    if (!appendf(out, cap, &u,
        "\n【回填格式】（每行一级，级别:结论:说明）\n"
        "V0:PASS:逐字节一致\n"
        "V1:PASS:指令与 CFG 一致\n"
        "V2:FAIL:差分第 3 组输入不一致\n"
        "V3:PASS:已人工审查并记录缺口\n\n"
        "【诚实要求】\n"
        "1. 仅 V0/V1/V2 通过且匹配 golden 样本才可标「等价候选」。\n"
        "2. V3 人工审查通过只能标「未验证候选」，不构成等价证据。\n"
        "3. 差异未解释（说明为空）标「不可信」；重编译失败不等于源码错误、也不等于放行。\n"
        "4. 未通过任何级别不得标「已还原」；不覆盖原文件、不写回二进制。\n")) return -1;
    return (int)u;
}

/* ---------- 回填结果解析 ---------- */
/* 解析级别前缀：返回是否在 cap 内写入 level。 */
static bool parse_level(const char *s, size_t n, np_deq_level_t *out)
{
    char buf[32];
    size_t i = 0;
    if (n == 0 || n >= sizeof(buf)) return false;
    for (i = 0; i < n; i++) buf[i] = (char)toupper((unsigned char)s[i]);
    buf[i] = '\0';
    /* 支持 V0 / V0_REASSEMBLY / V0重汇编（后者含中文，按前缀匹配） */
    if (strncmp(buf, "V0", 2) == 0) { *out = NP_DEQ_V0_REASSEMBLY; return true; }
    if (strncmp(buf, "V1", 2) == 0) { *out = NP_DEQ_V1_RECOMPILE; return true; }
    if (strncmp(buf, "V2", 2) == 0) { *out = NP_DEQ_V2_BEHAVIOUR; return true; }
    if (strncmp(buf, "V3", 2) == 0) { *out = NP_DEQ_V3_HUMAN; return true; }
    return false;
}

int np_dc5_parse_results(const char *text, np_dc5_check_t *out, size_t cap)
{
    const char *cur;
    int count = 0;
    if (!text || !out || cap == 0) return 0;
    cur = text;
    while (*cur) {
        char line[512];
        const char *nl = strchr(cur, '\n');
        size_t len = nl ? (size_t)(nl - cur) : strlen(cur);
        const char *c1, *c2;
        size_t n1;
        np_deq_level_t lvl;
        np_dc5_check_t *dst;
        bool pass;
        /* 局部拷贝：绝不修改调用者的输入缓冲区（只读） */
        if (len >= sizeof(line)) len = sizeof(line) - 1;
        memcpy(line, cur, len);
        line[len] = '\0';

        c1 = strchr(line, ':');
        c2 = c1 ? strchr(c1 + 1, ':') : NULL;
        if (c1 && c2) {
            n1 = (size_t)(c1 - line);
            while (n1 > 0 && isspace((unsigned char)line[n1 - 1])) n1--;
            if (parse_level(line, n1, &lvl)) {
                const char *p = c1 + 1;
                char verdict[8] = {0};
                size_t vi = 0;
                while (*p && isspace((unsigned char)*p)) p++;
                while (vi < sizeof(verdict) - 1 && *p && *p != ':' && !isspace((unsigned char)*p))
                    verdict[vi++] = (char)toupper((unsigned char)*p++);
                verdict[vi] = '\0';
                if (strcmp(verdict, "PASS") == 0) pass = true;
                else if (strcmp(verdict, "FAIL") == 0) pass = false;
                else pass = false;  /* 未识别结论按 FAIL 处理（fail-closed） */
                if (count < (int)cap) {
                    dst = &out[count++];
                    memset(dst, 0, sizeof(*dst));
                    dst->level = lvl;
                    dst->passed = pass;
                    fscpy(dst->detail, sizeof(dst->detail), c2 + 1);
                }
            }
        }
        if (!nl) break;
        cur = nl + 1;
    }
    return count;
}

/* ---------- 决策（复用 np_deq_evaluate） ---------- */
/* 静态 check 回调：从解析结果数组按 level 取；缺失级别返回 FAIL + 空 detail
 * （→ np_deq 标「不可信」并 fail-closed）。 */
typedef struct {
    const np_dc5_check_t *checks;
    int n;
} static_check_ctx_t;

static np_deq_check_t static_check(np_deq_level_t level,
                                   const char *original, const char *candidate,
                                   void *user)
{
    static_check_ctx_t *ctx = (static_check_ctx_t *)user;
    np_deq_check_t c;
    int i;
    (void)original; (void)candidate;
    memset(&c, 0, sizeof(c));
    c.level = level;
    c.passed = false;                /* 默认 fail-closed */
    for (i = 0; i < ctx->n; i++) {
        if (ctx->checks[i].level == level) {
            c.passed = ctx->checks[i].passed;
            fscpy(c.detail, sizeof(c.detail), ctx->checks[i].detail);
            break;
        }
    }
    return c;
}

np_dc5_status_t np_dc5_verify(const np_dc_result_t *dc, const np_dc2_result_t *dc2,
                              np_deq_level_t required,
                              const np_dc5_check_t *checks, int nchecks,
                              const np_deq_golden_t *golden,
                              const char *const *candidate_points, size_t npoints,
                              const char *known_gaps,
                              np_dc5_result_t *out)
{
    static_check_ctx_t ctx;
    const char *cand_code;
    if (!dc || !out) return NP_DC5_ERR_ARG;
    if (required < NP_DEQ_V0_REASSEMBLY || required > NP_DEQ_V3_HUMAN)
        return NP_DC5_ERR_ARG;
    if (!checks || nchecks <= 0) return NP_DC5_ERR_PARSE;
    memset(out, 0, sizeof(*out));
    out->candidate = true;
    out->required = required;
    fscpy(out->source, sizeof(out->source), dc->source);
    fscpy(out->func_name, sizeof(out->func_name), dc->func_name);
    out->func_addr = dc->func_addr;
    if (dc2) extract_signature(dc2, out->candidate_sig, sizeof(out->candidate_sig));
    out->nparsed = nchecks;

    ctx.checks = checks;
    ctx.n = nchecks;
    cand_code = (dc2 && dc2->code[0]) ? dc2->code : dc->code;
    out->deq = np_deq_evaluate(required, dc->code, cand_code,
                               static_check, &ctx, golden,
                               candidate_points, npoints, known_gaps);
    return NP_DC5_OK;
}

/* ---------- 渲染 ---------- */
int np_dc5_render(const np_dc5_result_t *r, char *out, size_t cap)
{
    size_t u = 0;
    int i;
    const np_deq_result_t *d;
    if (!r || !out || cap < 128) return -1;
    d = &r->deq;
    if (!appendf(out, cap, &u, "# DC5 分级等价验证 · %s\n\n", r->func_name)) return -1;
    if (!appendf(out, cap, &u,
        "- 来源：%s @0x%llx · 候选签名：%s\n"
        "- 要求级别：%s · 达到：%s\n"
        "- 判定：%s%s · golden %s · 回填 %d 级\n\n",
        r->source, (unsigned long long)r->func_addr,
        r->candidate_sig[0] ? r->candidate_sig : "(未提供)",
        np_deq_level_name(r->required),
        np_deq_level_name(d->achieved_level),
        d->untrustworthy ? "【不可信】" : "",
        np_deq_verdict_name(d->verdict),
        d->golden_matched ? "匹配" : "未匹配",
        r->nparsed)) return -1;

    if (!appendf(out, cap, &u, "## V0–V3 逐级结果\n\n")) return -1;
    for (i = 0; i < (int)d->nchecks; i++) {
        const np_deq_check_t *c = &d->checks[i];
        if (!appendf(out, cap, &u, "- %s：%s%s%s\n",
            np_deq_level_name(c->level), c->passed ? "通过" : "未通过",
            c->detail[0] ? " · " : "", c->detail[0] ? c->detail : "")) return -1;
    }
    if (d->nchecks == 0) {
        if (!appendf(out, cap, &u, "- 无有效回填，未执行任何级别（fail-closed）\n")) return -1;
    }
    if (!appendf(out, cap, &u, "\n")) return -1;

    /* 结论标注：诚实边界。 */
    if (d->verdict == NP_DEQ_EQUIVALENT) {
        if (!appendf(out, cap, &u,
            "> 达到「等价候选」：V0–V2 通过且匹配 golden 样本；仍非原始源码。\n")) return -1;
    } else if (d->verdict == NP_DEQ_NOT_EQUIVALENT) {
        if (!appendf(out, cap, &u,
            "> 判定「不等价」：级别未通过（fail-closed），不得标为已还原。\n")) return -1;
    } else {
        if (!appendf(out, cap, &u,
            "> 判定「未验证候选」：未达等价门槛或仅 V3 人工审查；不得标为已还原。\n")) return -1;
    }
    if (d->untrustworthy) {
        if (!appendf(out, cap, &u,
            "> ⚠ 不可信：存在未解释差异，须解释后才能重新评估。\n")) return -1;
    }
    if (d->known_gaps[0]) {
        if (!appendf(out, cap, &u, "\n**已知缺口**：%s\n", d->known_gaps)) return -1;
    }
    return (int)u;
}
