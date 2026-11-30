/* np_layout.c — D4: 自适应布局数据层（UI-free，纯 C99）。见 np_layout.h。 */
#include "np_layout.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* 优先级表：顺序 = rapideditor.c dock 链顺序（AI 最高，sidebar 最低）。
 * min_w = 该面板可工作的最小宽度，沿用各 dock 的 min_second 量级。 */
typedef struct {
    unsigned bit;
    int      min_w;
    const char *name;
} lay_panel_t;

static const lay_panel_t LAY_PANELS[NP_LAY_PANEL_COUNT] = {
    { NP_LAY_P_AI,        320, "AI 助手" },
    { NP_LAY_P_WORKBENCH, 360, "工作台" },
    { NP_LAY_P_PLAN,      320, "计划" },
    { NP_LAY_P_OOXML,     300, "OOXML" },
    { NP_LAY_P_REVIEW,    320, "评审" },
    { NP_LAY_P_B4,        320, "B4" },
    { NP_LAY_P_AGENT,     320, "Agent" },
    { NP_LAY_P_T8,        300, "T8" },
    { NP_LAY_P_C1,        320, "文档智能" },
    { NP_LAY_P_C4,        320, "AI 时间线" },
    { NP_LAY_P_RAG,       320, "项目检索" },
    { NP_LAY_P_COLLAB,    320, "协作评审" },
    { NP_LAY_P_MM,        300, "多模态" },
    { NP_LAY_P_SIDEBAR,   175, "侧边栏" }
};

/* 断点了解决「允许几个高优面板参与竞争」，宽度预算解决「放不放得下」。
 * 两者取交集；dock 互斥链最终只显示一个，故 rank 最小且放得下的胜出。 */
static int rank_cap_of(int bp)
{
    if (bp == NP_LAY_BP_COMPACT) return 2;
    if (bp == NP_LAY_BP_MEDIUM)  return 6;
    return NP_LAY_PANEL_COUNT;
}

static const char *bp_name(int bp)
{
    if (bp == NP_LAY_BP_COMPACT) return "COMPACT";
    if (bp == NP_LAY_BP_MEDIUM)  return "MEDIUM";
    return "WIDE";
}

/* 位计数：只用于决策摘要里的「折叠 N 项」。 */
static unsigned popcount_bits(unsigned v)
{
    unsigned n = 0;
    while (v) { v &= v - 1u; n++; }
    return n;
}

static bool cfg_valid(const np_layout_cfg_t *cfg)
{
    if (!cfg) return false;
    if (cfg->compact_th < 320 || cfg->compact_th > 10000) return false;
    if (cfg->medium_th <= cfg->compact_th || cfg->medium_th > 20000) return false;
    if (cfg->sidebar_reserve < 0 || cfg->sidebar_reserve > 1000) return false;
    if (cfg->dock_reserve < 0 || cfg->dock_reserve > 2000) return false;
    if (cfg->auto_apply != 0 && cfg->auto_apply != 1) return false;
    return true;
}

void np_layout_cfg_init(np_layout_cfg_t *cfg)
{
    if (!cfg) return;
    cfg->compact_th = 900;
    cfg->medium_th = 1400;
    cfg->sidebar_reserve = 175;
    cfg->dock_reserve = 260;
    cfg->auto_apply = 0;
}

float np_layout_clamp_ratio(float ratio, float min1, float min2, float avail)
{
    float lo, hi;
    if (!isfinite(ratio) || !isfinite(min1) || !isfinite(min2) ||
        !isfinite(avail)) return 0.5f;
    if (avail <= 0.0f || min1 < 0.0f || min2 < 0.0f) return 0.5f;
    if (min1 + min2 >= avail) return 0.5f;   /* 与 cui_split 超界缩减一致 */
    lo = min1 / avail;
    hi = 1.0f - min2 / avail;
    if (lo < 0.02f) lo = 0.02f;
    if (hi > 0.98f) hi = 0.98f;
    if (lo > hi) return 0.5f;
    if (ratio < lo) ratio = lo;
    if (ratio > hi) ratio = hi;
    return ratio;
}

bool np_layout_plan(const np_layout_cfg_t *cfg, int view_w,
                    unsigned active, np_layout_plan_t *out)
{
    int bp, budget, rank = 0, cap;
    unsigned chosen = 0;
    bool sidebar_on;
    size_t i;

    if (!out) return false;
    if (!cfg_valid(cfg) || view_w <= 0 || view_w > 100000) return false;
    if (active & ~NP_LAY_PANEL_ALL) return false;
    memset(out, 0, sizeof(np_layout_plan_t));
    out->rank = -1;
    out->ratio = 1.0f;

    sidebar_on = (active & NP_LAY_P_SIDEBAR) != 0;
    budget = view_w - NP_LAY_MAIN_MIN -
             (sidebar_on ? cfg->sidebar_reserve : 0);

    if (view_w < cfg->compact_th) bp = NP_LAY_BP_COMPACT;
    else if (view_w < cfg->medium_th) bp = NP_LAY_BP_MEDIUM;
    else bp = NP_LAY_BP_WIDE;
    cap = rank_cap_of(bp);

    /* 预算可负：合法的「全折叠」规划，不拒绝。 */
    for (i = 0; i < NP_LAY_PANEL_COUNT; i++) {
        const lay_panel_t *p = &LAY_PANELS[i];
        if (!(active & p->bit)) continue;
        if (rank < cap && budget >= cfg->dock_reserve &&
            budget >= p->min_w && chosen == 0)
            chosen = p->bit;
        rank++;
    }

    out->bp = bp;
    out->view_w = view_w;
    out->budget = budget;
    out->visible = chosen;
    out->folded = active & ~chosen;
    out->rank_cap = cap;
    if (chosen) {
        int min_w = 0;
        for (i = 0; i < NP_LAY_PANEL_COUNT; i++)
            if (LAY_PANELS[i].bit == chosen) min_w = LAY_PANELS[i].min_w;
        out->rank = 0;
        for (i = 0; i < NP_LAY_PANEL_COUNT; i++) {
            if (active & LAY_PANELS[i].bit) {
                if (LAY_PANELS[i].bit == chosen) break;
                out->rank++;
            }
        }
        out->ratio = np_layout_clamp_ratio(0.72f, (float)min_w,
                                           (float)NP_LAY_MAIN_MIN,
                                           (float)view_w);
    }
    return true;
}

const char *np_layout_panel_name(unsigned bit)
{
    size_t i;
    if (bit == 0) return "(none)";
    for (i = 0; i < NP_LAY_PANEL_COUNT; i++)
        if (LAY_PANELS[i].bit == bit) return LAY_PANELS[i].name;
    return "?";
}

bool np_layout_plan_render(const np_layout_plan_t *p, char *out, size_t cap)
{
    int n;
    char tmp[NP_LAY_PLAN_CAP];
    if (!p || !out || cap == 0) return false;
    n = snprintf(tmp, sizeof tmp,
                 "断点 %s | 视口 %dpx | dock 预算 %dpx | 可见 %s"
                 " | 折叠 %u 项 | ratio %.4f | 上限 %d",
                 bp_name(p->bp), p->view_w, p->budget,
                 np_layout_panel_name(p->visible),
                 p->folded ? popcount_bits(p->folded) : 0u,
                 p->ratio, p->rank_cap);
    if (n <= 0 || (size_t)n >= sizeof tmp || (size_t)n >= cap) {
        out[0] = '\0';                 /* 整条拒绝，不留半截文本 */
        return false;
    }
    memcpy(out, tmp, (size_t)n + 1);
    return true;
}

/* ---------------- 单行配置：compact|medium|sidebar|dock|auto ---------------- */

static bool parse_uint(const char *s, int *out, int hi)
{
    int v = 0;
    if (!s || !*s) return false;
    for (; *s; s++) {
        int d;
        if (*s < '0' || *s > '9') return false;
        d = *s - '0';
        if (v > (hi - d) / 10) return false;
        v = v * 10 + d;
    }
    *out = v;
    return true;
}

bool np_layout_cfg_save(const np_layout_cfg_t *cfg, char *out, size_t cap)
{
    int n;
    char tmp[NP_LAY_CFG_SAVE_CAP];
    if (!cfg_valid(cfg) || !out || cap == 0) return false;
    n = snprintf(tmp, sizeof tmp, "%d|%d|%d|%d|%d",
                 cfg->compact_th, cfg->medium_th, cfg->sidebar_reserve,
                 cfg->dock_reserve, cfg->auto_apply);
    if (n <= 0 || (size_t)n >= sizeof tmp || (size_t)n >= cap) {
        out[0] = '\0';
        return false;
    }
    memcpy(out, tmp, (size_t)n + 1);
    return true;
}

bool np_layout_cfg_load(np_layout_cfg_t *cfg, const char *s)
{
    np_layout_cfg_t tmp;
    char buf[NP_LAY_CFG_SAVE_CAP];
    char *f[5];
    int nf = 0;
    char *p;

    if (!cfg || !s || !*s || strlen(s) >= sizeof buf) return false;
    memcpy(buf, s, strlen(s) + 1);
    f[nf++] = buf;
    for (p = buf; *p; p++) {
        if (*p == '|') {
            if (nf >= 5) return false;
            *p = '\0';
            f[nf++] = p + 1;
        } else if (*p == ';' || *p < ' ' || *p > '~') return false;
    }
    if (nf != 5) return false;
    if (!parse_uint(f[0], &tmp.compact_th, 10000) ||
        !parse_uint(f[1], &tmp.medium_th, 20000) ||
        !parse_uint(f[2], &tmp.sidebar_reserve, 1000) ||
        !parse_uint(f[3], &tmp.dock_reserve, 2000) ||
        !parse_uint(f[4], &tmp.auto_apply, 1)) return false;
    if (tmp.auto_apply != 0 && tmp.auto_apply != 1) return false;
    if (!cfg_valid(&tmp)) return false;
    *cfg = tmp;
    return true;
}
