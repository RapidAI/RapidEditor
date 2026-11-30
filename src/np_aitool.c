/* np_aitool.c — T6: AI 工具选择与计划卡（实现）.
 *
 * 纯 C99 / UI-free / 只读。只做「选择 + 计划」，不下载/安装/执行命令。
 */
#include "np_aitool.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- 小工具 ---- */
static void scpy(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    snprintf(dst, cap, "%s", src);
}

static void appendf(char *buf, size_t cap, size_t *used, const char *fmt, ...)
{
    va_list ap;
    int n;
    if (!buf || cap == 0 || !used || !fmt) return;
    if (*used >= cap - 1) return;
    va_start(ap, fmt);
    n = vsnprintf(buf + *used, cap - *used, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n >= cap - *used) *used = cap - 1;
    else *used += (size_t)n;
}

/* 清洗：剥离控制字符，保留可打印 ASCII 与 UTF-8 多字节序列（>=0x80），
 * 避免把 AI 返回的中文理由整段剥掉；换行/制表折叠为空格。 */
static void sanitize(char *dst, size_t cap, const char *src)
{
    size_t i = 0;
    const char *p;
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    for (p = src; *p && i + 1 < cap; ++p) {
        unsigned char c = (unsigned char)*p;
        if (c >= 0x20 && c != 0x7f) dst[i++] = (char)c;  /* 含 UTF-8 高位字节 */
        else if (c == '\n' || c == '\r' || c == '\t') { if (i + 1 < cap) dst[i++] = ' '; }
    }
    dst[i] = '\0';
}

/* 层名（与 np_ti_tier_name 同值；本地实现以解除对 toolinstall.c 的链接依赖，
 * 本模块只依赖 np_toolinstall.h 的类型定义）。 */
static const char *tier_name(np_ti_tier_t t)
{
    switch (t) {
    case NP_TI_TIER_BUNDLED:    return "bundled";
    case NP_TI_TIER_INSTALLED:  return "installed";
    case NP_TI_TIER_SYSTEM:     return "system";
    case NP_TI_TIER_OFFLINE_HINT: return "offline-hint";
    case NP_TI_TIER_NONE:       return "none";
    }
    return "?";
}

static int find_candidate(const np_aitool_candidates_t *c, const char *tool_id)
{
    int i;
    if (!c || !tool_id || !*tool_id) return -1;
    for (i = 0; i < c->n && i < NP_AT_MAX_CANDIDATES; i++) {
        if (strcmp(c->items[i].tool_id, tool_id) == 0) return i;
    }
    return -1;
}

/* ---- 状态名 ---- */
const char *np_aitool_status_name(np_aitool_status_t s)
{
    switch (s) {
    case NP_AT_OK:         return "OK";
    case NP_AT_ERR_ARG:    return "ERR_ARG";
    case NP_AT_ERR_FULL:   return "ERR_FULL";
    case NP_AT_ERR_NOCAND: return "ERR_NOCAND";
    case NP_AT_ERR_NOGRANT:return "ERR_NOGRANT";
    }
    return "?";
}

const char *np_aitool_source_name(np_aitool_source_t s)
{
    switch (s) {
    case NP_AT_SRC_RULE: return "rule";
    case NP_AT_SRC_AI:   return "ai";
    case NP_AT_SRC_NONE: return "none";
    }
    return "?";
}

/* ---- 候选管理 ---- */
void np_aitool_candidates_init(np_aitool_candidates_t *c)
{
    if (!c) return;
    memset(c, 0, sizeof(*c));
}

np_aitool_status_t np_aitool_candidates_add(np_aitool_candidates_t *c,
                                            const char *tool_id, np_ti_tier_t tier,
                                            bool need_install, bool arch_ok,
                                            const char *detail)
{
    int i;
    if (!c || !tool_id || !*tool_id) return NP_AT_ERR_ARG;
    for (i = 0; i < c->n && i < NP_AT_MAX_CANDIDATES; i++) {
        if (strcmp(c->items[i].tool_id, tool_id) == 0) {
            /* 去重更新 */
            c->items[i].tier = tier;
            c->items[i].need_install = need_install;
            c->items[i].arch_ok = arch_ok;
            scpy(c->items[i].detail, sizeof c->items[i].detail, detail ? detail : "");
            return NP_AT_OK;
        }
    }
    if (c->n >= NP_AT_MAX_CANDIDATES) return NP_AT_ERR_FULL;
    i = c->n++;
    memset(&c->items[i], 0, sizeof c->items[i]);
    scpy(c->items[i].tool_id, sizeof c->items[i].tool_id, tool_id);
    c->items[i].tier = tier;
    c->items[i].need_install = need_install;
    c->items[i].arch_ok = arch_ok;
    scpy(c->items[i].detail, sizeof c->items[i].detail, detail ? detail : "");
    return NP_AT_OK;
}

/* ---- 上下文构造 ---- */
int np_aitool_build_context(const np_platform_t *plat, const char *purpose,
                            np_arch_t need_arch,
                            const np_aitool_candidates_t *cands,
                            const np_ti_pick_t *rule,
                            char *out, size_t cap)
{
    size_t used = 0;
    int i;
    if (!out || cap == 0) return -1;
    out[0] = '\0';
    appendf(out, cap, &used, "T6 AI 工具选择上下文（无二进制字节，无网络）\n");
    appendf(out, cap, &used, "任务目的：%s\n", purpose && *purpose ? purpose : "(未指定)");
    appendf(out, cap, &used, "目标架构：%s\n", np_arch_name(need_arch));
    if (plat) {
        appendf(out, cap, &used, "平台：%s / %s / %d-bit · JDK=%s objdump=%s ghidra=%s capstone-v6=%s\n",
                np_os_name(plat->os), np_arch_name(plat->arch), plat->pointer_bits,
                plat->has_jdk ? "yes" : "no", plat->has_objdump ? "yes" : "no",
                plat->has_ghidra ? "yes" : "no", plat->has_capstone_v6 ? "yes" : "no");
    }
    if (rule && rule->tool_id[0])
        appendf(out, cap, &used, "规则候选（T7）：%s · 层=%s · %s\n",
                rule->tool_id, tier_name(rule->tier), rule->reason);
    appendf(out, cap, &used, "白名单候选工具（仅可从这些中选择）：\n");
    if (!cands || cands->n <= 0) {
        appendf(out, cap, &used, "  (无)\n");
    } else {
        for (i = 0; i < cands->n && i < NP_AT_MAX_CANDIDATES; i++) {
            const np_aitool_candidate_t *c = &cands->items[i];
            appendf(out, cap, &used, "  - %s · 层=%s · %s%s%s\n",
                    c->tool_id, tier_name(c->tier),
                    c->arch_ok ? "架构支持" : "架构不支持",
                    c->need_install ? " · 需安装" : " · 已就绪",
                    c->detail[0] ? c->detail : "");
        }
    }
    appendf(out, cap, &used,
            "请输出：tool_id | 理由 | 置信度(0-100)。tool_id 必须来自上述白名单候选，否则无效。\n");
    return (int)used;
}

/* ---- 添加步骤 ---- */
static void add_step(np_aitool_plan_t *p, const char *title, const char *detail,
                     int status, int action)
{
    int i;
    if (!p || p->nsteps >= NP_AT_MAX_STEPS) {
        if (p) p->truncated = true;
        return;
    }
    i = p->nsteps++;
    scpy(p->steps[i].title, sizeof p->steps[i].title, title ? title : "");
    scpy(p->steps[i].detail, sizeof p->steps[i].detail, detail ? detail : "");
    p->steps[i].status = status;
    p->steps[i].action = action;
}

/* ---- 解析 AI 回填并应用 ---- */
bool np_aitool_apply_ai(np_aitool_plan_t *out,
                        const np_aitool_candidates_t *cands,
                        const char *ai_text)
{
    char buf[512];
    char tool[48], reason[NP_AT_MAX_REASON], conf_s[16];
    char *p1, *p2;
    int ci, conf;
    char *end = NULL;
    if (!out || !cands || !ai_text || !*ai_text) return false;
    sanitize(buf, sizeof buf, ai_text);
    p1 = strchr(buf, '|');
    if (!p1) return false;
    *p1 = '\0';
    p2 = strchr(p1 + 1, '|');
    if (p2) *p2 = '\0';
    scpy(tool, sizeof tool, buf);
    /* trim tool */
    {
        char *s = tool;
        while (*s == ' ' || *s == '\t') s++;
        memmove(tool, s, strlen(s) + 1);
        { size_t n = strlen(tool); while (n && (tool[n-1]==' ' || tool[n-1]=='\t')) tool[--n]='\0'; }
    }
    ci = find_candidate(cands, tool);
    if (ci < 0) return false;  /* fail-closed：白名单外工具 */
    scpy(reason, sizeof reason, p1 + 1);
    /* trim 首尾空白 */
    {
        char *s = reason;
        while (*s == ' ' || *s == '\t') s++;
        memmove(reason, s, strlen(s) + 1);
        { size_t n = strlen(reason); while (n && (reason[n-1]==' ' || reason[n-1]=='\t')) reason[--n]='\0'; }
    }
    conf_s[0] = '\0';
    if (p2) {
        char *s = p2 + 1;
        while (*s == ' ' || *s == '\t') s++;
        scpy(conf_s, sizeof conf_s, s);
    }
    conf = conf_s[0] ? (int)strtol(conf_s, &end, 10) : 50;
    if (end == conf_s || conf < 0) conf = 50;
    if (conf > 100) conf = 100;

    out->source_kind = NP_AT_SRC_AI;
    out->ai_used = true;
    scpy(out->chosen_tool, sizeof out->chosen_tool, cands->items[ci].tool_id);
    out->chosen_tier = cands->items[ci].tier;
    scpy(out->reason, sizeof out->reason, reason[0] ? reason : "AI 决策（未提供理由）");
    out->conf = conf;
    return true;
}

/* ---- 主决策 ---- */
np_aitool_status_t np_aitool_decide(const np_platform_t *plat,
                                    const char *purpose, np_arch_t need_arch,
                                    const np_aitool_candidates_t *cands,
                                    const np_ti_pick_t *rule,
                                    bool total_granted,
                                    np_aitool_decide_fn decide_fn, void *user,
                                    const char *source,
                                    np_aitool_plan_t *out)
{
    int pick = -1;
    char ctx[NP_AT_MAX_CTX];
    char ai_out[1024];
    const np_aitool_candidate_t *chosen;
    if (!out) return NP_AT_ERR_ARG;
    memset(out, 0, sizeof(*out));
    out->candidate = true;
    out->total_granted = total_granted;
    out->source_kind = NP_AT_SRC_NONE;
    scpy(out->purpose, sizeof out->purpose, purpose && *purpose ? purpose : "(未指定)");
    out->arch = need_arch;
    scpy(out->source, sizeof out->source, source ? source : "(current)");
    scpy(out->note, sizeof out->note,
         "候选·待确认；T6 只做工具选择与计划，不下载/安装/执行命令。"
         "实际安装须经 T3/T4 白名单源+哈希校验+隔离目录+版本固定，回滚见 T8；"
         "二进制不上传，AI 决策经注入回调提供。");

    /* 1) 规则首选：rule 若在白名单且架构支持则用之；否则取第一个架构支持候选 */
    if (rule && rule->tool_id[0]) {
        int r = find_candidate(cands, rule->tool_id);
        if (r >= 0 && cands->items[r].arch_ok) pick = r;
    }
    if (pick < 0 && cands) {
        int i;
        for (i = 0; i < cands->n && i < NP_AT_MAX_CANDIDATES; i++) {
            if (cands->items[i].arch_ok) { pick = i; break; }
        }
    }
    if (pick < 0) {
        add_step(out, "工具选择失败", "无可用白名单候选（架构不匹配或候选为空）",
                 NP_AT_PLAN_FAILED, 3);
        return NP_AT_ERR_NOCAND;
    }

    /* 2) 默认采用规则选择 */
    out->source_kind = NP_AT_SRC_RULE;
    scpy(out->chosen_tool, sizeof out->chosen_tool, cands->items[pick].tool_id);
    out->chosen_tier = cands->items[pick].tier;
    out->conf = 60;  /* 规则选择基准置信度 */
    if (rule && rule->tool_id[0] && strcmp(rule->tool_id, out->chosen_tool) == 0)
        scpy(out->reason, sizeof out->reason, rule->reason);
    else
        scpy(out->reason, sizeof out->reason, "规则挑选：白名单候选中的首个架构支持工具");

    /* 3) AI 决策（可选，fail-closed） */
    if (decide_fn) {
        if (np_aitool_build_context(plat, purpose, need_arch, cands, rule,
                                    ctx, sizeof ctx) < 0) return NP_AT_ERR_ARG;
        ai_out[0] = '\0';
        if (decide_fn(ctx, ai_out, sizeof ai_out, user) && ai_out[0]) {
            if (np_aitool_apply_ai(out, cands, ai_out)) {
                /* 应用成功：out 已切到 AI 决策 */
            } else {
                out->ai_rejected = true;   /* AI 无效/白名单外 -> 保持规则选择 */
            }
        } else {
            out->ai_rejected = true;       /* 回调不可用 -> 保持规则选择 */
        }
    }

    {
        int ci = find_candidate(cands, out->chosen_tool);
        if (ci < 0) ci = pick;  /* 防御：理论上不会发生，兜底到规则首选 */
        chosen = &cands->items[ci];
    }

    /* 4) 生成计划步骤 */
    if (!total_granted) {
        out->needs_grant = true;
        add_step(out, "请求首次总授权",
                 "允许自动准备分析工具（一次授权，之后不再逐步询问）；未授权则不执行任何安装/调用",
                 NP_AT_PLAN_PENDING, 0);
    } else {
        add_step(out, "检查自动准备授权", "已获首次总授权，后台执行不再逐步询问",
                 NP_AT_PLAN_DONE, 0);
    }
    if (chosen->need_install || chosen->tier == NP_TI_TIER_OFFLINE_HINT) {
        char detail[NP_AT_MAX_REASON];
        char src_tag[48];
        scpy(src_tag, sizeof src_tag, chosen->detail[0] ? chosen->detail : "白名单源");
        snprintf(detail, sizeof detail, "将自动安装 %s（%s）到隔离目录，校验哈希与版本后启用",
                 chosen->tool_id, src_tag);
        add_step(out, "准备工具链", detail, NP_AT_PLAN_PENDING, 1);
    }
    {
        char detail[NP_AT_MAX_REASON];
        char task[48];
        scpy(task, sizeof task, out->purpose);
        snprintf(detail, sizeof detail, "将调用 %s（%s）完成「%s」；来源=%s，置信度=%d/100",
                 chosen->tool_id, tier_name(chosen->tier), task,
                 np_aitool_source_name(out->source_kind), out->conf);
        add_step(out, "执行分析", detail, NP_AT_PLAN_PENDING, 2);
    }
    if (out->ai_rejected) {
        add_step(out, "AI 决策未采纳", "AI 输出无效或工具不在白名单，已 fail-closed 退回规则选择",
                 NP_AT_PLAN_SKIPPED, 3);
    }

    return total_granted ? NP_AT_OK : NP_AT_ERR_NOGRANT;
}

/* ---- 报告 / 可执行性 ---- */
bool np_aitool_executable(const np_aitool_plan_t *p)
{
    if (!p) return false;
    return p->total_granted && !p->needs_grant && p->chosen_tool[0] &&
           p->source_kind != NP_AT_SRC_NONE;
}

int np_aitool_render(const np_aitool_plan_t *p, char *out, size_t cap)
{
    size_t used = 0;
    int i;
    if (!p || !out || cap == 0) return -1;
    out[0] = '\0';
    appendf(out, cap, &used, "# T6 AI 工具选择与计划卡报告\n\n");
    appendf(out, cap, &used, "> 候选·待确认 · 只选择+计划，不下载/安装/执行 · 不联网/spawn\n\n");
    appendf(out, cap, &used, "## 决策\n\n");
    appendf(out, cap, &used, "- 任务：%s · 目标架构：%s\n", p->purpose, np_arch_name(p->arch));
    appendf(out, cap, &used, "- 选中工具：**%s** · 层：%s\n",
            p->chosen_tool[0] ? p->chosen_tool : "(无)",
            tier_name(p->chosen_tier));
    appendf(out, cap, &used, "- 来源：%s · 置信度：%d/100%s\n",
            np_aitool_source_name(p->source_kind), p->conf,
            p->candidate ? " · 候选·待确认" : "");
    if (p->reason[0]) appendf(out, cap, &used, "- 理由：%s\n", p->reason);
    appendf(out, cap, &used, "- 授权：%s%s\n",
            p->total_granted ? "已获首次总授权" : "未获总授权（需一次性授权）",
            p->needs_grant ? " · 仍需授权" : "");
    appendf(out, cap, &used, "- AI 决策：%s%s\n",
            p->ai_used ? "已采纳" : (p->ai_rejected ? "已拒绝（fail-closed）" : "未参与"),
            p->conf > 0 ? "" : "");
    appendf(out, cap, &used, "- 是否可执行：%s\n", np_aitool_executable(p) ? "是" : "否");

    appendf(out, cap, &used, "\n## 计划步骤\n\n");
    for (i = 0; i < p->nsteps && i < NP_AT_MAX_STEPS; i++) {
        const np_aitool_step_t *s = &p->steps[i];
        appendf(out, cap, &used, "%d. **%s** — %s（状态=%d，动作=%d）\n",
                i + 1, s->title, s->detail, s->status, s->action);
    }
    appendf(out, cap, &used, "\n## Provenance\n\n");
    appendf(out, cap, &used, "- 来源标记：%s\n", p->source);
    appendf(out, cap, &used, "- 步骤数：%d%s\n", p->nsteps, p->truncated ? "（已截断）" : "");
    appendf(out, cap, &used, "\n> %s\n", p->note);
    return (int)used;
}
