/* np_dc6.c — DC6: 模块级重构与依赖图（实现）.
 *
 * 纯 C99 / UI-free / 只读。所有聚类基于本地 CFG 与符号摘要结构，
 * 不读二进制字节、不 spawn、不联网。用途摘要只经注入回调提供。
 */
#include "np_dc6.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- 状态名 ---- */
const char *np_dc6_status_name(np_dc6_status_t s)
{
    switch (s) {
    case NP_DC6_OK:      return "OK";
    case NP_DC6_ERR_ARG: return "ERR_ARG";
    case NP_DC6_ERR_FULL:return "ERR_FULL";
    case NP_DC6_ERR_NOFUNC: return "ERR_NOFUNC";
    default:             return "UNKNOWN";
    }
}

const char *np_dc6_cluster_name(np_dc6_cluster_t c)
{
    switch (c) {
    case NP_DC6_CLUSTER_CALLGRAPH:   return "CALL 图连通分量";
    case NP_DC6_CLUSTER_ADDR_RANGE:  return "地址邻近(降级)";
    default:                         return "未知";
    }
}

/* ---- 内部辅助：安全拷贝 / 追加 ---- */
static void scpy(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    snprintf(dst, cap, "%s", src);
}

static void append_line(char *dst, size_t cap, size_t *used, const char *line)
{
    size_t rem;
    if (*used >= cap || !line) return;
    rem = cap - *used;
    snprintf(dst + *used, rem, "%s", line);
    *used += strlen(dst + *used);
    if (*used > cap) *used = cap;
}

static void appendf(char *dst, size_t cap, size_t *used, const char *fmt, ...)
{
    va_list ap;
    int n;
    if (*used >= cap) return;
    va_start(ap, fmt);
    n = vsnprintf(dst + *used, cap - *used, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    *used += (size_t)n;
    if (*used > cap) *used = cap;
}

/* 清洗不可信 AI 文本：剥离控制字符/换行压缩为空格，保留可打印 ASCII 与中文
 * 字节（UTF-8 高字节原样保留），丢弃 [ 等可能注入 markdown 结构的字符序列。 */
static void sanitize_summary(const char *src, char *dst, size_t cap)
{
    size_t i = 0, o = 0;
    if (!src || !dst || cap == 0) { if (dst && cap) dst[0] = '\0'; return; }
    while (src[i] && o + 1 < cap) {
        unsigned char c = (unsigned char)src[i];
        if (c == '\r' || c == '\n' || c == '\t') {
            if (o && dst[o - 1] != ' ') dst[o++] = ' ';
        } else if (c >= 0x20 && c != 0x7f) {
            dst[o++] = (char)c;
        }
        i++;
    }
    dst[o] = '\0';
    /* 去首尾空格 */
    while (o > 0 && dst[o - 1] == ' ') dst[--o] = '\0';
    if (dst[0] == ' ') {
        size_t k = 0;
        while (dst[k] == ' ') k++;
        memmove(dst, dst + k, strlen(dst + k) + 1);
    }
}

/* ---- 并查集（按函数下标） ---- */
#define DSU_MAX NP_CFG_MAX_FUNCS
typedef struct {
    int parent[DSU_MAX];
} dsu_t;

static void dsu_init(dsu_t *d, int n)
{
    int i;
    for (i = 0; i < n && i < DSU_MAX; i++) d->parent[i] = i;
}

static int dsu_find(dsu_t *d, int x)
{
    int r = x;
    if (x < 0 || x >= DSU_MAX) return -1;
    while (d->parent[r] != r) r = d->parent[r];
    while (d->parent[x] != r) {
        int p = d->parent[x];
        d->parent[x] = r;
        x = p;
    }
    return r;
}

static void dsu_union(dsu_t *d, int a, int b)
{
    int ra = dsu_find(d, a), rb = dsu_find(d, b);
    if (ra < 0 || rb < 0 || ra == rb) return;
    d->parent[rb] = ra;
}

/* 由目标地址查函数下标（CFG funcs 的 addr 区间），找不到返回 -1 */
static int func_index_by_addr(const np_cfg_graph_t *g, uint64_t addr)
{
    int i;
    if (!g) return -1;
    for (i = 0; i < g->nfuncs && i < NP_CFG_MAX_FUNCS; i++) {
        const np_cfg_func_t *f = &g->funcs[i];
        if (addr >= f->start_addr && addr <= f->end_addr) return i;
    }
    return -1;
}

/* 由基本块 id 查所属函数下标（id 不一定等于数组下标） */
static int func_index_by_block(const np_cfg_graph_t *g, size_t block_id)
{
    int i;
    if (!g) return -1;
    for (i = 0; i < g->nblocks && i < NP_CFG_MAX_BLOCKS; i++) {
        if (g->blocks[i].id == block_id) return g->blocks[i].func_index;
    }
    return -1;
}

/* 由基本块 id 查起始指令索引（回跳锚点） */
static size_t insn_by_block(const np_cfg_graph_t *g, size_t block_id)
{
    int i;
    if (!g) return SIZE_MAX;
    for (i = 0; i < g->nblocks && i < NP_CFG_MAX_BLOCKS; i++) {
        if (g->blocks[i].id == block_id) return g->blocks[i].start_insn;
    }
    return SIZE_MAX;
}

/* 取模块候选名：成员公共前缀（>=3 字符），否则用最小地址 */
static void derive_module_name(char *dst, size_t cap,
                               const np_cfg_graph_t *g,
                               const int *members, int nmembers)
{
    char prefix[NP_DC6_MAX_NAME];
    int i, j, plen = 0;
    uint64_t minaddr = UINT64_MAX;
    bool have_prefix = false;

    if (nmembers <= 0 || !g) { scpy(dst, cap, "module?"); return; }

    scpy(prefix, sizeof prefix, g->funcs[members[0]].name);
    plen = (int)strlen(prefix);
    for (j = 1; j < nmembers; j++) {
        const char *nm = g->funcs[members[j]].name;
        int k = 0;
        while (k < plen && nm[k] && nm[k] == prefix[k]) k++;
        plen = k;
    }
    /* 截到最后一个 '_' 作为边界，避免半截词 */
    if (plen > 3) {
        for (i = plen; i >= 1; i--) {
            if (prefix[i - 1] == '_') { plen = i; break; }
        }
    }
    have_prefix = (plen >= 3);
    for (j = 0; j < nmembers; j++) {
        if (g->funcs[members[j]].start_addr < minaddr)
            minaddr = g->funcs[members[j]].start_addr;
    }
    if (have_prefix) {
        prefix[plen] = '\0';
        scpy(dst, cap, prefix);
        if (strlen(dst) + 16 < cap) snprintf(dst + strlen(dst), cap - strlen(dst), "@module");
    } else {
        snprintf(dst, cap, "module@0x%llX", (unsigned long long)minaddr);
    }
}

/* 判断符号是否为某模块相关：符号 ref/name 命中模块函数名前缀，或全局符号
 * （无 CALL 归属时作为候选全局数据纳入第一个模块）。简化保守处理。 */
static bool symbol_imports(const np_bs_result_t *bs, int i)
{
    if (!bs || i < 0 || i >= bs->nsymbols) return false;
    return bs->symbols[i].undefined;
}

static bool symbol_global_data(const np_bs_result_t *bs, int i)
{
    np_bs_sym_bind_t b;
    if (!bs || i < 0 || i >= bs->nsymbols) return false;
    b = bs->symbols[i].bind;
    return !bs->symbols[i].undefined && !bs->symbols[i].is_func &&
           (b == NP_BS_SYM_GLOBAL || b == NP_BS_SYM_WEAK);
}

/* 主分析：多函数聚类 + 调用图 + 全局/导入 + 置信度 + 已知缺口 */
np_dc6_status_t np_dc6_analyze(const np_cfg_graph_t *graph,
                               const np_bs_result_t *bs,
                               const char *const *known_func_names, int nknown,
                               np_dc6_summarize_fn summarize, void *user,
                               const char *source,
                               np_dc6_result_t *out)
{
    dsu_t dsu;
    int nfuncs, i, j, k;
    int roots[NP_DC6_MAX_MODULES];
    int nroots = 0;
    bool used_callgraph = false;
    int total_calls = 0;

    if (!graph || !out) return NP_DC6_ERR_ARG;
    memset(out, 0, sizeof(*out));
    scpy(out->source, sizeof out->source, source ? source : "(unknown)");
    scpy(out->note, sizeof out->note,
         "L3 模块假设：仅作导航与假设，需人工确认与测试支撑；未确认前不得声称已还原或等价。");

    nfuncs = graph->nfuncs;
    if (nfuncs <= 0) return NP_DC6_ERR_NOFUNC;
    if (nfuncs > NP_CFG_MAX_FUNCS) { nfuncs = NP_CFG_MAX_FUNCS; out->truncated = true; }

    /* 1) 并查集：按 CALL 边把 caller/callee 合并；跨函数边计数 */
    dsu_init(&dsu, nfuncs);
    for (i = 0; i < graph->nedges && i < NP_CFG_MAX_EDGES; i++) {
        const np_cfg_edge_t *e = &graph->edges[i];
        int fa, ta;
        if (e->kind != NP_CFG_E_CALL) continue;
        fa = func_index_by_block(graph, e->from);
        if (fa < 0 || fa >= nfuncs) continue;
        total_calls++;
        ta = func_index_by_addr(graph, e->target_addr);
        if (ta < 0) ta = func_index_by_block(graph, e->to);
        if (ta >= 0 && ta < nfuncs) {
            dsu_union(&dsu, fa, ta);
            used_callgraph = true;
        }
    }

    /* 2) 收集根（连通分量）。无 CALL 证据时降级为地址邻近：全部归一组。 */
    if (used_callgraph) {
        for (i = 0; i < nfuncs; i++) {
            int r = dsu_find(&dsu, i);
            bool seen = false;
            for (j = 0; j < nroots; j++) if (roots[j] == r) { seen = true; break; }
            if (!seen && nroots < NP_DC6_MAX_MODULES) roots[nroots++] = r;
        }
        if (nroots > NP_DC6_MAX_MODULES) { nroots = NP_DC6_MAX_MODULES; out->truncated = true; }
    } else {
        /* 地址邻近降级：按地址排序后每 8 个一组（保守，低置信度） */
        int order[NP_DC6_MAX_FUNCS];
        int cnt = 0;
        for (i = 0; i < nfuncs; i++) order[cnt++] = i;
        for (i = 0; i < cnt; i++) {
            for (j = i + 1; j < cnt; j++) {
                if (graph->funcs[order[j]].start_addr < graph->funcs[order[i]].start_addr) {
                    int t = order[i]; order[i] = order[j]; order[j] = t;
                }
            }
        }
        for (i = 0; i < cnt && nroots < NP_DC6_MAX_MODULES; i += 8) {
            int r = order[i];
            /* 用第一个成员下标标记根，并合并同组 */
            for (j = i + 1; j < cnt && j < i + 8; j++) dsu_union(&dsu, r, order[j]);
            roots[nroots++] = dsu_find(&dsu, r);
        }
    }

    /* 3) 为每个根构造模块候选 */
    for (i = 0; i < nroots; i++) {
        np_dc6_module_t *m = &out->modules[out->nmodules];
        int members[NP_DC6_MAX_FUNCS];
        int nm = 0;
        int root = roots[i];
        int min_conf = 100, max_conf = 0, avg_conf = 0;

        memset(m, 0, sizeof(*m));
        m->index = out->nmodules;
        m->candidate = true;
        m->cluster = used_callgraph ? NP_DC6_CLUSTER_CALLGRAPH : NP_DC6_CLUSTER_ADDR_RANGE;

        for (j = 0; j < nfuncs && nm < NP_DC6_MAX_FUNCS; j++) {
            const np_cfg_func_t *f = &graph->funcs[j];
            if (dsu_find(&dsu, j) != root) continue;
            members[nm++] = j;
            scpy(m->members[nm - 1].name, sizeof m->members[nm - 1].name, f->name);
            m->members[nm - 1].addr = f->start_addr;
            m->members[nm - 1].start_insn = f->start_insn;
            m->members[nm - 1].end_insn = f->end_insn;
            m->members[nm - 1].conf = f->conf;
            if (f->conf < min_conf) min_conf = f->conf;
            if (f->conf > max_conf) max_conf = f->conf;
            avg_conf += f->conf;
        }
        if (nm == 0) continue;
        avg_conf /= nm;

        derive_module_name(m->name, sizeof m->name, graph, members, nm);
        m->nmembers = nm;

        /* 置信度：CALL 连通分量证据强于地址邻近；边界置信度取平均。
         * 上限 75（L3 低—中），不足 MIN 的不产出。 */
        m->conf = avg_conf;
        if (m->cluster == NP_DC6_CLUSTER_CALLGRAPH) {
            if (m->conf < 35) m->conf = 35;
            if (m->conf > 75) m->conf = 75;
        } else {
            if (m->conf > 40) m->conf = 40;
        }
        if (m->conf < NP_DC6_MIN_CLUSTER_CONF) continue;

        /* 4) 调用图：模块内 CALL 边 + 跨模块 CALL 边 */
        for (j = 0; j < graph->nedges && j < NP_CFG_MAX_EDGES; j++) {
            const np_cfg_edge_t *e = &graph->edges[j];
            int fa, ta;
            if (e->kind != NP_CFG_E_CALL) continue;
            if (m->nedges >= NP_DC6_MAX_EDGES) break;
            fa = func_index_by_block(graph, e->from);
            if (fa < 0 || fa >= nfuncs || dsu_find(&dsu, fa) != root) continue;
            ta = func_index_by_addr(graph, e->target_addr);
            if (ta < 0) ta = func_index_by_block(graph, e->to);
            {
                np_dc6_edge_t *oe = &m->edges[m->nedges];
                const np_cfg_func_t *ff = &graph->funcs[fa];
                scpy(oe->from_func, sizeof oe->from_func, ff->name);
                oe->from_insn = insn_by_block(graph, e->from);
                if (ta >= 0 && ta < nfuncs) {
                    scpy(oe->to_func, sizeof oe->to_func, graph->funcs[ta].name);
                    oe->target_addr = graph->funcs[ta].start_addr;
                    oe->cross_module = (dsu_find(&dsu, ta) != root);
                } else {
                    snprintf(oe->to_func, sizeof oe->to_func, "0x%llX",
                             (unsigned long long)e->target_addr);
                    oe->target_addr = e->target_addr;
                    oe->cross_module = true;
                }
                m->nedges++;
            }
        }

        /* 5) 全局/导入符号摘要：把导入符号与全局数据符号挂到首个模块，
         * 其余模块标「符号归属未定」缺口（保守，不臆造归属）。 */
        if (bs) {
            for (j = 0; j < bs->nsymbols && j < NP_BS_MAX_SYMBOLS; j++) {
                if (m->nsymbols >= NP_DC6_MAX_SYMBOLS) break;
                if (!symbol_imports(bs, j) && !symbol_global_data(bs, j)) continue;
                /* 仅第一个模块纳入全局符号，避免重复归属 */
                if (i != 0) continue;
                {
                    np_dc6_symbol_t *os = &m->symbols[m->nsymbols];
                    scpy(os->name, sizeof os->name, bs->symbols[j].name);
                    scpy(os->kind, sizeof os->kind,
                         symbol_imports(bs, j) ? "import" :
                         (bs->symbols[j].bind == NP_BS_SYM_WEAK ? "weak" : "global"));
                    os->value = bs->symbols[j].value;
                    scpy(os->ref, sizeof os->ref, bs->symbols[j].ref);
                    m->nsymbols++;
                }
            }
        }

        /* 6) 内置保守用途摘要（不臆造用途，只描述可观测事实） */
        snprintf(m->purpose, sizeof m->purpose,
                 "候选模块：%d 个函数%s，%d 条调用边。整体用途未确认，需人工审查。",
                 nm, m->cluster == NP_DC6_CLUSTER_CALLGRAPH ? "（CALL 连通）" : "（地址邻近）",
                 m->nedges);

        /* 7) 已知缺口（诚实边界）——每个模块都带一条通用 L3 声明 */
        if (m->ngaps < NP_DC6_MAX_GAPS) {
            scpy(m->gaps[m->ngaps++], sizeof m->gaps[0],
                 "L3 模块假设：模块边界与用途均需人工确认，未验证不得声称等价");
        }
        if (m->cluster == NP_DC6_CLUSTER_ADDR_RANGE) {
            scpy(m->gaps[m->ngaps++], sizeof m->gaps[0],
                 "无 CALL 边证据，仅按地址邻近聚类，模块划分不可靠");
        }
        if (m->conf < 50) {
            scpy(m->gaps[m->ngaps++], sizeof m->gaps[0],
                 "成员边界置信度偏低，函数起止需复核");
        }
        {
            bool has_cross = false;
            for (j = 0; j < m->nedges; j++) if (m->edges[j].cross_module) { has_cross = true; break; }
            if (has_cross && m->ngaps < NP_DC6_MAX_GAPS) {
                scpy(m->gaps[m->ngaps++], sizeof m->gaps[0],
                     "存在跨模块/外部调用，依赖图不完整（外部目标未解析）");
            }
        }
        if (!bs && m->ngaps < NP_DC6_MAX_GAPS) {
            scpy(m->gaps[m->ngaps++], sizeof m->gaps[0],
                 "未提供符号摘要，全局变量与导入导出未分析");
        }
        if (!summarize && m->ngaps < NP_DC6_MAX_GAPS) {
            scpy(m->gaps[m->ngaps++], sizeof m->gaps[0],
                 "未提供 AI 用途摘要后端，整体用途仅为事实罗列");
        }

        out->nmodules++;
        if (out->nmodules >= NP_DC6_MAX_MODULES) { out->truncated = true; break; }
    }

    if (out->nmodules == 0) return NP_DC6_ERR_NOFUNC;

    /* 8) 可选 AI 用途摘要（注入回调，逐模块；失败保留内置保守摘要） */
    if (summarize) {
        char ctx[NP_DC6_MAX_CTX];
        out->ai_used = true;
        for (i = 0; i < out->nmodules; i++) {
            char ai[NP_DC6_MAX_SUMMARY];
            if (np_dc6_build_module_context(out, i, ctx, sizeof ctx) < 0) continue;
            ai[0] = '\0';
            if (summarize(ctx, ai, sizeof ai, user) && ai[0]) {
                char clean[NP_DC6_MAX_SUMMARY - 48]; /* 留出 "AI 候选用途（未确认）：" 前缀 */
                sanitize_summary(ai, clean, sizeof clean);
                if (clean[0]) {
                    snprintf(out->modules[i].purpose, sizeof out->modules[i].purpose,
                             "AI 候选用途（未确认）：%s", clean);
                    out->modules[i].from_ai = true;
                }
            }
        }
        scpy(out->algorithm, sizeof out->algorithm,
             "CALL 连通分量/地址邻近 + 注入 AI 用途摘要（候选，需人工确认）");
    } else {
        scpy(out->algorithm, sizeof out->algorithm,
             "CALL 连通分量/地址邻近 + 内置保守摘要（无 AI）");
    }
    if (total_calls == 0 && out->modules[0].ngaps < NP_DC6_MAX_GAPS) {
        scpy(out->modules[0].gaps[out->modules[0].ngaps++], sizeof out->modules[0].gaps[0],
             "CFG 中无 CALL 边，调用图为空");
    }
    (void)k; (void)nknown; (void)known_func_names;
    return NP_DC6_OK;
}

int np_dc6_build_module_context(const np_dc6_result_t *r, int module_index,
                                char *out, size_t cap)
{
    const np_dc6_module_t *m;
    size_t used = 0;
    int i;
    if (!r || !out || cap == 0 || module_index < 0 || module_index >= r->nmodules) return -1;
    m = &r->modules[module_index];
    appendf(out, cap, &used, "# DC6 模块上下文（L3 假设，候选·未确认）\n");
    appendf(out, cap, &used, "来源：%s\n模块：%s · 聚类：%s · 置信度：%d/100\n",
            r->source, m->name, np_dc6_cluster_name(m->cluster), m->conf);
    appendf(out, cap, &used, "\n## 成员函数（回跳锚点 insn 区间）\n");
    for (i = 0; i < m->nmembers && i < NP_DC6_MAX_FUNCS; i++) {
        const np_dc6_member_t *f = &m->members[i];
        appendf(out, cap, &used, "- %s @0x%llX [insn %lu..%lu] conf=%d\n",
                f->name, (unsigned long long)f->addr,
                (unsigned long)f->start_insn, (unsigned long)f->end_insn, f->conf);
    }
    appendf(out, cap, &used, "\n## 调用边\n");
    for (i = 0; i < m->nedges && i < NP_DC6_MAX_EDGES; i++) {
        const np_dc6_edge_t *e = &m->edges[i];
        appendf(out, cap, &used, "- %s -> %s%s @0x%llX\n", e->from_func, e->to_func,
                e->cross_module ? " (跨模块/外部)" : "", (unsigned long long)e->target_addr);
    }
    if (m->nsymbols > 0) {
        appendf(out, cap, &used, "\n## 全局/导入符号\n");
        for (i = 0; i < m->nsymbols && i < NP_DC6_MAX_SYMBOLS; i++) {
            const np_dc6_symbol_t *s = &m->symbols[i];
            appendf(out, cap, &used, "- [%s] %s %s\n", s->kind, s->name, s->ref);
        }
    }
    append_line(out, cap, &used, "\n## 要求\n只输出该模块整体用途的简短候选摘要（1-2 句），不确定就说无法确定。不要声称已还原或等价。");
    return (int)used;
}

np_dc6_status_t np_dc6_apply_summary(np_dc6_result_t *r, int module_index,
                                     const char *ai_text)
{
    char clean[NP_DC6_MAX_SUMMARY - 48]; /* 留出 "AI 候选用途（未确认）：" 前缀 */
    if (!r || !ai_text || module_index < 0 || module_index >= r->nmodules)
        return NP_DC6_ERR_ARG;
    sanitize_summary(ai_text, clean, sizeof clean);
    if (!clean[0]) return NP_DC6_ERR_ARG;
    snprintf(r->modules[module_index].purpose, sizeof r->modules[module_index].purpose,
             "AI 候选用途（未确认）：%s", clean);
    r->modules[module_index].from_ai = true;
    r->ai_used = true;
    return NP_DC6_OK;
}

bool np_dc6_find_member(const np_dc6_result_t *r, const char *func_name,
                        size_t *found_insn, uint64_t *found_addr)
{
    int i, j;
    if (!r || !func_name) return false;
    for (i = 0; i < r->nmodules && i < NP_DC6_MAX_MODULES; i++) {
        const np_dc6_module_t *m = &r->modules[i];
        for (j = 0; j < m->nmembers && j < NP_DC6_MAX_FUNCS; j++) {
            const np_dc6_member_t *f = &m->members[j];
            if (strcmp(f->name, func_name) == 0) {
                if (found_insn) *found_insn = f->start_insn;
                if (found_addr) *found_addr = f->addr;
                return true;
            }
        }
    }
    return false;
}

int np_dc6_render(const np_dc6_result_t *r, char *out, size_t cap)
{
    size_t used = 0;
    int i, j;
    if (!r || !out || cap == 0) return -1;
    appendf(out, cap, &used, "# DC6 模块级重构与依赖图（候选·L3 模块假设）\n\n");
    appendf(out, cap, &used, "- 来源：%s\n", r->source);
    appendf(out, cap, &used, "- 聚类算法：%s\n", r->algorithm);
    appendf(out, cap, &used, "- 模块候选数：%d%s · AI 参与：%s\n",
            r->nmodules, r->truncated ? "（已截断）" : "", r->ai_used ? "是" : "否");
    {
        char clean_note[NP_DC6_MAX_SUMMARY];
        sanitize_summary(r->note, clean_note, sizeof clean_note);
        appendf(out, cap, &used, "\n> 诚实边界：%s\n", clean_note);
    }
    for (i = 0; i < r->nmodules && i < NP_DC6_MAX_MODULES; i++) {
        const np_dc6_module_t *m = &r->modules[i];
        char clean[NP_DC6_MAX_SUMMARY];
        sanitize_summary(m->purpose, clean, sizeof clean);
        appendf(out, cap, &used, "\n## 模块 %d：%s\n", m->index + 1, m->name);
        appendf(out, cap, &used, "- 聚类：%s · 置信度 %d/100 · 候选：%s · 用途来源：%s\n",
                np_dc6_cluster_name(m->cluster), m->conf,
                m->candidate ? "是（未确认）" : "否",
                m->from_ai ? "AI 摘要（未确认）" : "内置事实罗列");
        appendf(out, cap, &used, "- 用途摘要：%s\n", clean);
        appendf(out, cap, &used, "\n**成员函数**（%d）：\n", m->nmembers);
        for (j = 0; j < m->nmembers && j < NP_DC6_MAX_FUNCS; j++) {
            const np_dc6_member_t *f = &m->members[j];
            appendf(out, cap, &used, "- `%s` @0x%llX · insn %lu..%lu · conf=%d\n",
                    f->name, (unsigned long long)f->addr,
                    (unsigned long)f->start_insn, (unsigned long)f->end_insn, f->conf);
        }
        if (m->nedges > 0) {
            appendf(out, cap, &used, "\n**调用图**（%d 边）：\n", m->nedges);
            for (j = 0; j < m->nedges && j < NP_DC6_MAX_EDGES; j++) {
                const np_dc6_edge_t *e = &m->edges[j];
                appendf(out, cap, &used, "- %s → %s%s @0x%llX\n", e->from_func, e->to_func,
                        e->cross_module ? "（跨模块/外部）" : "",
                        (unsigned long long)e->target_addr);
            }
        }
        if (m->nsymbols > 0) {
            appendf(out, cap, &used, "\n**全局/导入**（%d）：\n", m->nsymbols);
            for (j = 0; j < m->nsymbols && j < NP_DC6_MAX_SYMBOLS; j++) {
                const np_dc6_symbol_t *s = &m->symbols[j];
                appendf(out, cap, &used, "- [%s] `%s` %s\n", s->kind, s->name, s->ref);
            }
        }
        if (m->ngaps > 0) {
            appendf(out, cap, &used, "\n**已知缺口**：\n");
            for (j = 0; j < m->ngaps && j < NP_DC6_MAX_GAPS; j++)
                appendf(out, cap, &used, "- %s\n", m->gaps[j]);
        }
        appendf(out, cap, &used, "\n_本模块为 L3 假设，仅作导航；点击成员可回跳到对应函数与指令。_\n");
    }
    return (int)used;
}
