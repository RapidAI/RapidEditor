/* np_dc8.c — DC8: 候选源码审查与生命周期（实现）.
 *
 * 只读审查会话：消费 DC2 候选源码，逐函数确认/拒绝，显式 promote 才进入
 * 文本轨；回写二进制一律要求 A3 Patch Job。全部状态变化记注入时钟审计。
 */
#include "np_dc8.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* ---------- 小工具（避开 MSVC C4996） ---------- */
static void scpy(char *d, size_t cap, const char *s)
{
    size_t i = 0;
    if (!d || cap == 0) return;
    if (!s) { d[0] = '\0'; return; }
    while (i + 1 < cap && s[i]) { d[i] = s[i]; i++; }
    d[i] = '\0';
}

static bool appendf(char *out, size_t cap, size_t *used,
                    const char *fmt, ...)
{
    va_list ap;
    int n;
    if (!out || !fmt || !used || *used >= cap) return false;
    va_start(ap, fmt);
    n = vsnprintf(out + *used, cap - *used, fmt, ap);
    va_end(ap);
    if (n < 0) return false;
    if ((size_t)n >= cap - *used) {
        *used = cap - 1;
        out[*used] = '\0';
        return false;
    }
    *used += (size_t)n;
    return true;
}

static void stamp(char *buf, size_t cap, np_dc8_clock_fn clock, void *user)
{
    if (clock) clock(buf, cap, user);
    else scpy(buf, cap, "unknown");
}

/* ---------- 名称 ---------- */
const char *np_dc8_status_name(np_dc8_status_t s)
{
    switch (s) {
        case NP_DC8_OK:                     return "OK";
        case NP_DC8_ERR_ARG:                return "参数错误";
        case NP_DC8_ERR_FULL:               return "容量不足";
        case NP_DC8_ERR_STATE:              return "状态不允许";
        case NP_DC8_ERR_NOT_CONFIRMED:      return "存在未确认/被拒绝函数";
        case NP_DC8_ERR_DUP:                return "重复函数名";
        case NP_DC8_ERR_PATCH_JOB_REQUIRED: return "必须新建 Patch Job";
        default:                            return "未知状态";
    }
}

const char *np_dc8_review_state_name(np_dc8_review_state_t s)
{
    switch (s) {
        case NP_DC8_PENDING:   return "未确认";
        case NP_DC8_CONFIRMED: return "已确认";
        case NP_DC8_REJECTED:  return "已拒绝";
        default:               return "未知";
    }
}

const char *np_dc8_doc_state_name(np_dc8_doc_state_t s)
{
    switch (s) {
        case NP_DC8_DOC_GENERATED: return "生成文档（只读）";
        case NP_DC8_DOC_REVIEWING: return "审查中";
        case NP_DC8_DOC_CONFIRMED: return "全部已确认（待另存）";
        case NP_DC8_DOC_PROMOTED:  return "已另存为源码（文本轨）";
        default:                   return "未知";
    }
}

const char *np_dc8_event_name(np_dc8_event_t e)
{
    switch (e) {
        case NP_DC8_EV_INIT:          return "会话初始化";
        case NP_DC8_EV_ADD:           return "加入候选";
        case NP_DC8_EV_CONFIRM:       return "逐函数确认";
        case NP_DC8_EV_REJECT:        return "逐函数拒绝";
        case NP_DC8_EV_PROMOTE:       return "另存为源码";
        case NP_DC8_EV_WRITE_BLOCKED: return "写回被拦截";
        default:                      return "未知事件";
    }
}

/* ---------- 审计 ---------- */
static void add_event(np_dc8_session_t *s, np_dc8_event_t kind,
                      const char *detail, np_dc8_clock_fn clock, void *user)
{
    np_dc8_audit_t *e;
    if (!s || s->nevents >= NP_DC8_MAX_EVENTS) return;
    e = &s->events[s->nevents++];
    memset(e, 0, sizeof(*e));
    e->kind = kind;
    stamp(e->timestamp, sizeof(e->timestamp), clock, user);
    scpy(e->detail, sizeof(e->detail), detail);
}

/* ---------- 会话生命周期 ---------- */
void np_dc8_init(np_dc8_session_t *s, const char *source,
                 np_dc8_clock_fn clock, void *user)
{
    char detail[NP_DC8_MAX_NOTE];
    if (!s) return;
    memset(s, 0, sizeof(*s));
    scpy(s->source, sizeof(s->source), source);
    s->doc_state = NP_DC8_DOC_GENERATED;
    s->readonly = true;
    snprintf(detail, sizeof(detail), "打开生成文档：%s（默认只读，带 provenance）",
             s->source[0] ? s->source : "(未命名)");
    add_event(s, NP_DC8_EV_INIT, detail, clock, user);
}

np_dc8_status_t np_dc8_add_candidate(np_dc8_session_t *s,
                                     const np_dc2_result_t *dc2,
                                     bool dc5_verified, const char *dc5_level,
                                     uint64_t base_revision,
                                     np_dc8_clock_fn clock, void *user)
{
    np_dc8_candidate_t *c;
    char detail[NP_DC8_MAX_NOTE];
    int i;

    if (!s || !dc2 || !dc2->func_name[0]) return NP_DC8_ERR_ARG;
    if (s->doc_state == NP_DC8_DOC_PROMOTED) return NP_DC8_ERR_STATE;
    if (s->ncands >= NP_DC8_MAX_FUNCS) return NP_DC8_ERR_FULL;
    for (i = 0; i < s->ncands; i++) {
        if (strcmp(s->cands[i].func_name, dc2->func_name) == 0)
            return NP_DC8_ERR_DUP;
    }
    if (s->nevents >= NP_DC8_MAX_EVENTS) return NP_DC8_ERR_FULL;

    c = &s->cands[s->ncands++];
    memset(c, 0, sizeof(*c));
    scpy(c->func_name, sizeof(c->func_name), dc2->func_name);
    c->func_addr = dc2->func_addr;
    c->lang = dc2->lang;
    c->from_ai = dc2->from_ai;
    c->dc5_verified = dc5_verified;
    if (dc5_verified && dc5_level) scpy(c->dc5_level, sizeof(c->dc5_level), dc5_level);
    else scpy(c->dc5_level, sizeof(c->dc5_level), "未验证候选");
    c->base_revision = base_revision;
    c->state = NP_DC8_PENDING;
    scpy(c->code, sizeof(c->code), dc2->code);

    snprintf(detail, sizeof(detail), "加入候选 %s @0x%llx（%s · %s · DC5:%s）",
             c->func_name, (unsigned long long)c->func_addr,
             np_dc2_lang_name(c->lang),
             c->from_ai ? "AI 后端" : "内置模板", c->dc5_level);
    add_event(s, NP_DC8_EV_ADD, detail, clock, user);
    return NP_DC8_OK;
}

bool np_dc8_all_confirmed(const np_dc8_session_t *s)
{
    int i;
    if (!s || s->ncands <= 0) return false;
    for (i = 0; i < s->ncands; i++)
        if (s->cands[i].state != NP_DC8_CONFIRMED) return false;
    return true;
}

int np_dc8_confirmed_count(const np_dc8_session_t *s)
{
    int i, n = 0;
    if (!s) return 0;
    for (i = 0; i < s->ncands; i++)
        if (s->cands[i].state == NP_DC8_CONFIRMED) n++;
    return n;
}

const np_dc8_candidate_t *np_dc8_candidate(const np_dc8_session_t *s,
                                           const char *func_name)
{
    int i;
    if (!s || !func_name) return NULL;
    for (i = 0; i < s->ncands; i++)
        if (strcmp(s->cands[i].func_name, func_name) == 0) return &s->cands[i];
    return NULL;
}

np_dc8_status_t np_dc8_mark(np_dc8_session_t *s, const char *func_name,
                            np_dc8_review_state_t state, const char *note,
                            np_dc8_clock_fn clock, void *user)
{
    np_dc8_candidate_t *c = NULL;
    char detail[NP_DC8_MAX_NOTE];
    int i;

    if (!s || !func_name) return NP_DC8_ERR_ARG;
    if (state != NP_DC8_PENDING && state != NP_DC8_CONFIRMED &&
        state != NP_DC8_REJECTED) return NP_DC8_ERR_ARG;
    if (s->doc_state == NP_DC8_DOC_PROMOTED) return NP_DC8_ERR_STATE;
    for (i = 0; i < s->ncands; i++) {
        if (strcmp(s->cands[i].func_name, func_name) == 0) {
            c = &s->cands[i];
            break;
        }
    }
    if (!c) return NP_DC8_ERR_ARG;
    if (s->nevents >= NP_DC8_MAX_EVENTS) return NP_DC8_ERR_FULL;

    c->state = state;
    scpy(c->note, sizeof(c->note), note);
    if (np_dc8_all_confirmed(s)) s->doc_state = NP_DC8_DOC_CONFIRMED;
    else s->doc_state = NP_DC8_DOC_REVIEWING;

    snprintf(detail, sizeof(detail), "%s：%s%s%s", func_name,
             np_dc8_review_state_name(state),
             (note && note[0]) ? " · " : "",
             (note && note[0]) ? note : "");
    add_event(s, state == NP_DC8_REJECTED ? NP_DC8_EV_REJECT : NP_DC8_EV_CONFIRM,
              detail, clock, user);
    return NP_DC8_OK;
}

np_dc8_status_t np_dc8_promote(np_dc8_session_t *s,
                               char *text_out, size_t cap,
                               np_dc8_clock_fn clock, void *user)
{
    size_t used = 0;
    char detail[NP_DC8_MAX_NOTE];
    int i;

    if (!s || !text_out || cap == 0) return NP_DC8_ERR_ARG;
    text_out[0] = '\0';
    if (s->doc_state == NP_DC8_DOC_PROMOTED) return NP_DC8_ERR_STATE;
    if (!np_dc8_all_confirmed(s)) return NP_DC8_ERR_NOT_CONFIRMED;
    if (s->nevents >= NP_DC8_MAX_EVENTS) return NP_DC8_ERR_FULL;

    for (i = 0; i < s->ncands; i++) {
        if (used > 0 && !appendf(text_out, cap, &used, "\n")) break;
        if (!appendf(text_out, cap, &used, "%s", s->cands[i].code)) break;
    }
    s->doc_state = NP_DC8_DOC_PROMOTED;
    s->readonly = false;
    snprintf(detail, sizeof(detail),
             "另存为源码：%d 个函数进入文本轨（候选·待确认，未经 DC5 等价验证不得标等价）",
             s->ncands);
    add_event(s, NP_DC8_EV_PROMOTE, detail, clock, user);
    return NP_DC8_OK;
}

np_dc8_status_t np_dc8_request_binary_write(np_dc8_session_t *s,
                                            size_t offset,
                                            char *guidance, size_t cap,
                                            np_dc8_clock_fn clock, void *user)
{
    char detail[NP_DC8_MAX_NOTE];
    uint64_t rev = 0;

    if (!s || !guidance || cap == 0) return NP_DC8_ERR_ARG;
    if (s->ncands > 0) rev = s->cands[0].base_revision;
    snprintf(guidance, cap,
             "回写二进制被拒绝（offset=0x%llx）。必须新建 A3 Patch Job："
             "以 base_revision=%llu 为基线选 text/binary/format 轨并提交 hunk，"
             "经 Review 后由 Patch 协议应用；DC8 不提供直接写字节路径。",
             (unsigned long long)offset, (unsigned long long)rev);
    snprintf(detail, sizeof(detail),
             "拦截写回请求 offset=0x%llx → 要求新建 A3 Patch Job",
             (unsigned long long)offset);
    add_event(s, NP_DC8_EV_WRITE_BLOCKED, detail, clock, user);
    return NP_DC8_ERR_PATCH_JOB_REQUIRED;
}

int np_dc8_render(const np_dc8_session_t *s, char *out, size_t cap)
{
    size_t used = 0;
    int i, rejected = 0;

    if (!s || !out || cap == 0) return -1;
    out[0] = '\0';
    for (i = 0; i < s->ncands; i++)
        if (s->cands[i].state == NP_DC8_REJECTED) rejected++;

    if (!appendf(out, cap, &used, "# DC8 候选源码审查报告\n\n") ||
        !appendf(out, cap, &used, "- 来源：%s\n", s->source[0] ? s->source : "(未命名)") ||
        !appendf(out, cap, &used, "- 生命周期：**%s**\n", np_dc8_doc_state_name(s->doc_state)) ||
        !appendf(out, cap, &used, "- 只读：%s\n", s->readonly ? "是（未进入文本轨）" : "否（已另存）") ||
        !appendf(out, cap, &used, "- 候选：%d 个 · 已确认 %d · 已拒绝 %d\n\n",
                 s->ncands, np_dc8_confirmed_count(s), rejected) ||
        !appendf(out, cap, &used, "## 逐函数审查\n\n") ||
        !appendf(out, cap, &used,
                 "| 函数 | 地址 | 语言 | 生成方式 | DC5 | 状态 | 审查 NOTE |\n"
                 "|---|---|---|---|---|---|---|\n"))
        return (int)used;

    for (i = 0; i < s->ncands; i++) {
        const np_dc8_candidate_t *c = &s->cands[i];
        if (!appendf(out, cap, &used, "| %s | 0x%llx | %s | %s | %s | %s | %s |\n",
                     c->func_name, (unsigned long long)c->func_addr,
                     np_dc2_lang_name(c->lang),
                     c->from_ai ? "AI 后端" : "内置模板",
                     c->dc5_level, np_dc8_review_state_name(c->state),
                     c->note[0] ? c->note : "—"))
            return (int)used;
    }

    if (!appendf(out, cap, &used, "\n## 生命周期审计\n\n")) return (int)used;
    for (i = 0; i < s->nevents; i++) {
        const np_dc8_audit_t *e = &s->events[i];
        if (!appendf(out, cap, &used, "- [%s] %s：%s\n",
                     e->timestamp[0] ? e->timestamp : "unknown",
                     np_dc8_event_name(e->kind),
                     e->detail[0] ? e->detail : "—"))
            return (int)used;
    }

    if (!appendf(out, cap, &used,
                 "\n## 诚实边界\n\n"
                 "- 候选源码默认只读；未经逐函数确认不得进入文本轨。\n"
                 "- 未匹配 DC5 分级等价的结论只能标「未验证候选」，不得声称等价。\n"
                 "- 回写二进制必须新建 A3 Patch Job；本模块不提供直接写字节路径。\n"
                 "- 逐函数 diff 由 UI 的 cui_diff_view 呈现；本模块不执行 diff、"
                 "不写文件、不 spawn、不硬链任何后端。\n"))
        return (int)used;

    return (int)used;
}
