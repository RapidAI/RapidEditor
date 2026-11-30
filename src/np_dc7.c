/* np_dc7.c — DC7: 符号与调试信息融合（实现）.
 *
 * 纯 C99 / UI-free / 只读。符号表与调试名文本均为本地输入，
 * 不读二进制字节、不 spawn、不联网。AI 候选名只经注入回调提供。
 */
#include "np_dc7.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- 状态名 ---- */
const char *np_dc7_status_name(np_dc7_status_t s)
{
    switch (s) {
    case NP_DC7_OK:          return "OK";
    case NP_DC7_ERR_ARG:     return "ERR_ARG";
    case NP_DC7_ERR_FULL:    return "ERR_FULL";
    case NP_DC7_ERR_NOEVIDENCE: return "ERR_NOEVIDENCE";
    default:                 return "UNKNOWN";
    }
}

const char *np_dc7_source_name(np_dc7_source_t s)
{
    switch (s) {
    case NP_DC7_SRC_SYMBOL:      return "symtab 符号";
    case NP_DC7_SRC_DWARF:       return "DWARF 调试名";
    case NP_DC7_SRC_PDB:         return "PDB 调试名";
    case NP_DC7_SRC_EXTERNAL:    return "外部导入名";
    case NP_DC7_SRC_AI_DC1:      return "AI·DC1 伪代码";
    case NP_DC7_SRC_AI_DC2:      return "AI·DC2 源码";
    case NP_DC7_SRC_AI_DC3:      return "AI·DC3 类型";
    case NP_DC7_SRC_AI_CUSTOM:   return "AI·注入候选";
    case NP_DC7_SRC_NONE:
    default:                     return "未知";
    }
}

bool np_dc7_source_is_strong(np_dc7_source_t s)
{
    return s >= NP_DC7_SRC_SYMBOL && s <= NP_DC7_SRC_EXTERNAL;
}

/* ---- 辅助 ---- */
static void scpy(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    snprintf(dst, cap, "%s", src);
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

/* L1 优先序：PDB > DWARF > symbol > external（数字越大越优先） */
static int strong_rank(np_dc7_source_t s)
{
    switch (s) {
    case NP_DC7_SRC_PDB:      return 4;
    case NP_DC7_SRC_DWARF:    return 3;
    case NP_DC7_SRC_SYMBOL:   return 2;
    case NP_DC7_SRC_EXTERNAL: return 1;
    default:                  return 0;
    }
}

/* 证据是否胜过当前 chosen：先比强弱等级，同级比 rank，再比 conf */
static bool evidence_wins(const np_dc7_evidence_t *e,
                          np_dc7_source_t chosen_src, int chosen_conf)
{
    bool e_strong = np_dc7_source_is_strong(e->source);
    bool c_strong = np_dc7_source_is_strong(chosen_src);
    if (e_strong != c_strong) return e_strong;   /* L1 恒胜 L2 */
    if (e_strong) {
        int er = strong_rank(e->source), cr = strong_rank(chosen_src);
        if (er != cr) return er > cr;
    }
    return e->conf > chosen_conf;
}

/* 按地址找/建条目 */
static np_dc7_entry_t *entry_for_addr_mut(np_dc7_result_t *r, uint64_t addr)
{
    int i;
    for (i = 0; i < r->nentries && i < NP_DC7_MAX_ENTRIES; i++) {
        if (r->entries[i].addr == addr) return &r->entries[i];
    }
    if (r->nentries >= NP_DC7_MAX_ENTRIES) { r->truncated = true; return NULL; }
    {
        np_dc7_entry_t *e = &r->entries[r->nentries++];
        memset(e, 0, sizeof(*e));
        e->addr = addr;
        e->chosen_source = NP_DC7_SRC_NONE;
        return e;
    }
}

/* 向条目追加证据并按需更新仲裁结果。conflict = 出现不同名字。 */
static bool add_evidence(np_dc7_entry_t *e, const np_dc7_evidence_t *ev)
{
    int i;
    if (!e || !ev) return false;
    /* 同名同来源：保留置信度更高者，避免重复 */
    for (i = 0; i < e->nevidence && i < NP_DC7_MAX_ALIASES; i++) {
        if (e->ev[i].source == ev->source &&
            strcmp(e->ev[i].name, ev->name) == 0) {
            if (ev->conf > e->ev[i].conf) {
                int delta = ev->conf - e->ev[i].conf;
                e->ev[i].conf = ev->conf;
                if (strcmp(e->chosen_name, ev->name) == 0) e->chosen_conf += delta;
            }
            return true;
        }
    }
    if (e->nevidence >= NP_DC7_MAX_ALIASES) return false;
    e->ev[e->nevidence++] = *ev;
    /* 冲突：已有 chosen 且名字不同 */
    if (e->chosen_source != NP_DC7_SRC_NONE &&
        strcmp(e->chosen_name, ev->name) != 0)
        e->conflict = true;
    if (e->chosen_source == NP_DC7_SRC_NONE ||
        evidence_wins(ev, e->chosen_source, e->chosen_conf)) {
        scpy(e->chosen_name, sizeof e->chosen_name, ev->name);
        e->chosen_source = ev->source;
        e->chosen_conf = ev->conf;
    }
    return true;
}

/* 严格解析十六进制地址：必须至少一位有效 hex 数字且无尾随字符。
 * strtoull("garbage",...) 会静默返回 0，必须校验 endptr 防止误收无效行。 */
static bool parse_hex_addr(const char *s, uint64_t *out)
{
    const char *p = s;
    char *endp = NULL;
    unsigned long long v;
    if (!p || !*p) return false;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2;
    if (!*p) return false;
    v = strtoull(p, &endp, 16);
    if (endp == p || *endp != '\0') return false; /* 无有效数字 / 有非法尾随 */
    if (out) *out = (uint64_t)v;
    return true;
}

/* 解析一行调试名文本：0xADDR NAME [kind] [source]。
 * 返回 true 并填 out；失败返回 false（调用方计 skipped）。 */
static bool parse_name_line(const char *line, np_dc7_evidence_t *out)
{
    char buf[NP_DC7_MAX_SOURCE * 2];
    char addr_s[64], name[NP_DC7_MAX_NAME], kind[32], src[32];
    int n;
    uint64_t addr;
    if (!line || !out) return false;
    scpy(buf, sizeof buf, line);
    /* 去首尾空白 */
    {
        char *p = buf, *q;
        while (*p == ' ' || *p == '\t') p++;
        q = p + strlen(p);
        while (q > p && (q[-1] == ' ' || q[-1] == '\t' || q[-1] == '\r' || q[-1] == '\n')) *--q = '\0';
        if (!*p || *p == '#') return false;
        n = sscanf(p, "%63s %95s %31s %31s", addr_s, name, kind, src);
    }
    if (n < 2) return false;
    if (!parse_hex_addr(addr_s, &addr)) return false; /* 无效地址行：忽略 */
    memset(out, 0, sizeof(*out));
    out->addr = (uint64_t)addr;
    scpy(out->name, sizeof out->name, name);
    /* kind 默认 unknown */
    if (n >= 3 && (strcmp(kind, "func") == 0 || strcmp(kind, "var") == 0 ||
                   strcmp(kind, "type") == 0)) {
        scpy(out->detail, sizeof out->detail, kind);
    } else {
        scpy(out->detail, sizeof out->detail, "unknown");
        /* 若第 3 段其实是 source，则改读它 */
        if (n >= 3 && (strcmp(kind, "dwarf") == 0 || strcmp(kind, "pdb") == 0 ||
                       strcmp(kind, "sym") == 0 || strcmp(kind, "external") == 0 ||
                       strcmp(kind, "ai") == 0))
            scpy(src, sizeof src, kind);
    }
    if (n >= 4 || (n >= 3 && (strcmp(kind, "dwarf") == 0 || strcmp(kind, "pdb") == 0 ||
                              strcmp(kind, "sym") == 0 || strcmp(kind, "external") == 0 ||
                              strcmp(kind, "ai") == 0))) {
        if (strcmp(src, "dwarf") == 0) out->source = NP_DC7_SRC_DWARF;
        else if (strcmp(src, "pdb") == 0) out->source = NP_DC7_SRC_PDB;
        else if (strcmp(src, "sym") == 0) out->source = NP_DC7_SRC_SYMBOL;
        else if (strcmp(src, "ai") == 0) out->source = NP_DC7_SRC_AI_CUSTOM;
        else out->source = NP_DC7_SRC_EXTERNAL;
    } else {
        out->source = NP_DC7_SRC_EXTERNAL;
    }
    if (np_dc7_source_is_strong(out->source)) {
        out->conf = (out->source == NP_DC7_SRC_PDB || out->source == NP_DC7_SRC_DWARF) ? 90 : 85;
        out->candidate = false;
    } else {
        out->conf = 45;
        out->candidate = true;
    }
    return true;
}

/* 把解析出的证据并入结果（统一入口，供符号/调试/AI 复用） */
static bool ingest(np_dc7_result_t *r, const np_dc7_evidence_t *ev)
{
    np_dc7_entry_t *e = entry_for_addr_mut(r, ev->addr);
    if (!e) return false;
    return add_evidence(e, ev);
}

/* 主融合 */
np_dc7_status_t np_dc7_fuse(const np_bs_result_t *bs,
                            const char *debug_text,
                            const np_dc_result_t *dc,
                            const np_dc2_result_t *dc2,
                            const np_dc3_result_t *dc3,
                            np_dc7_name_fn name_fn, void *user,
                            const char *source,
                            np_dc7_result_t *out)
{
    int i;
    if (!out) return NP_DC7_ERR_ARG;
    memset(out, 0, sizeof(*out));
    scpy(out->source, sizeof out->source, source ? source : "(unknown)");
    scpy(out->note, sizeof out->note,
         "L1 已有符号/DWARF/PDB 恒优先；AI 命名仅作候选别名并列保留，不覆盖、不写回。来源与置信度并列，可回跳地址。");

    /* 1) L1 符号表（已有符号，强证据） */
    if (bs) {
        for (i = 0; i < bs->nsymbols && i < NP_BS_MAX_SYMBOLS; i++) {
            const np_bs_symbol_t *s = &bs->symbols[i];
            np_dc7_evidence_t ev;
            if (!s->name[0]) continue;
            memset(&ev, 0, sizeof ev);
            ev.source = NP_DC7_SRC_SYMBOL;
            scpy(ev.name, sizeof ev.name, s->name);
            ev.addr = s->value;
            ev.conf = s->is_func ? 88 : 85;
            ev.candidate = false;
            scpy(ev.detail, sizeof ev.detail, s->undefined ? "UNDEF/import" :
                 (s->is_func ? "STT_FUNC" : "data"));
            if (!ingest(out, &ev)) { out->truncated = true; break; }
        }
        /* 导入函数也作为 L1 证据（地址 0 的按名字归并，不臆造地址） */
        for (i = 0; i < bs->nimports && i < NP_BS_MAX_IMPORTS; i++) {
            const np_bs_import_t *im = &bs->imports[i];
            np_dc7_evidence_t ev;
            if (!im->name[0]) continue;
            memset(&ev, 0, sizeof ev);
            ev.source = NP_DC7_SRC_SYMBOL;
            scpy(ev.name, sizeof ev.name, im->name);
            ev.addr = 0;  /* 导入地址未知，不臆造 */
            ev.conf = 80;
            ev.candidate = false;
            {
                char lib[sizeof ev.detail - 8];
                scpy(lib, sizeof lib, im->lib[0] ? im->lib : "?");
                snprintf(ev.detail, sizeof ev.detail, "import:%s", lib);
            }
            if (!ingest(out, &ev)) { out->truncated = true; break; }
        }
    }

    /* 2) L1 调试名文本导入（外部工具产出，本模块只解析文本） */
    if (debug_text && debug_text[0]) {
        const char *p = debug_text;
        while (*p) {
            const char *eol = strchr(p, '\n');
            size_t len = eol ? (size_t)(eol - p) : strlen(p);
            char line[NP_DC7_MAX_SOURCE * 2];
            np_dc7_evidence_t ev;
            if (len >= sizeof line) len = sizeof line - 1;
            memcpy(line, p, len);
            line[len] = '\0';
            if (parse_name_line(line, &ev)) {
                if (ingest(out, &ev)) out->nimported++;
                else out->truncated = true;
            } else if (line[0] && line[0] != '#') {
                out->nskipped++;
            }
            if (!eol) break;
            p = eol + 1;
        }
    }

    /* 3) L2 AI 候选名（DC1/DC2/DC3）——按 func_addr 归并，不覆盖 L1 */
    if (dc && dc->func_name[0]) {
        np_dc7_evidence_t ev;
        memset(&ev, 0, sizeof ev);
        ev.source = NP_DC7_SRC_AI_DC1;
        scpy(ev.name, sizeof ev.name, dc->func_name);
        ev.addr = dc->func_addr;
        ev.conf = dc->conf > 0 && dc->conf <= 60 ? dc->conf : 45;
        ev.candidate = true;
        scpy(ev.detail, sizeof ev.detail, "pseudocode candidate");
        ingest(out, &ev);
    }
    if (dc2 && dc2->func_name[0]) {
        np_dc7_evidence_t ev;
        memset(&ev, 0, sizeof ev);
        ev.source = NP_DC7_SRC_AI_DC2;
        scpy(ev.name, sizeof ev.name, dc2->func_name);
        ev.addr = dc2->func_addr;
        ev.conf = dc2->conf > 0 && dc2->conf <= 60 ? dc2->conf : 45;
        ev.candidate = true;
        scpy(ev.detail, sizeof ev.detail, dc2->from_ai ? "AI source candidate" : "template candidate");
        ingest(out, &ev);
    }
    if (dc3 && dc3->func_name[0]) {
        np_dc7_evidence_t ev;
        memset(&ev, 0, sizeof ev);
        ev.source = NP_DC7_SRC_AI_DC3;
        scpy(ev.name, sizeof ev.name, dc3->func_name);
        ev.addr = dc3->func_addr;
        ev.conf = 50;
        ev.candidate = true;
        scpy(ev.detail, sizeof ev.detail, "type/signature candidate");
        ingest(out, &ev);
    }

    /* 4) 可选注入 AI 候选名回调（UI 剪贴板回填，不联网/spawn） */
    if (name_fn) {
        char ctx[NP_DC7_MAX_CTX], ai[NP_DC7_MAX_CTX];
        if (np_dc7_build_context(out, ctx, sizeof ctx) >= 0) {
            ai[0] = '\0';
            if (name_fn(ctx, ai, sizeof ai, user) && ai[0]) {
                out->ai_used = true;
                np_dc7_apply_ai_names(out, ai);
            }
        }
    }

    /* 5) 统计冲突数 */
    for (i = 0; i < out->nentries && i < NP_DC7_MAX_ENTRIES; i++)
        if (out->entries[i].conflict) out->nconflicts++;

    if (out->nentries == 0) return NP_DC7_ERR_NOEVIDENCE;
    return NP_DC7_OK;
}

int np_dc7_build_context(const np_dc7_result_t *r, char *out, size_t cap)
{
    size_t used = 0;
    int i;
    if (!r || !out || cap == 0) return -1;
    appendf(out, cap, &used, "# DC7 符号融合上下文（强证据优先，候选·只读）\n");
    appendf(out, cap, &used, "来源：%s · 条目 %d · 冲突 %d\n",
            r->source, r->nentries, r->nconflicts);
    appendf(out, cap, &used, "\n规则：L1 已有符号/DWARF/PDB 优先；AI 名只作候选别名。\n");
    appendf(out, cap, &used, "\n## 已归并证据\n");
    for (i = 0; i < r->nentries && i < NP_DC7_MAX_ENTRIES; i++) {
        const np_dc7_entry_t *e = &r->entries[i];
        int j;
        appendf(out, cap, &used, "- 0x%llX 选用：%s（%s，%d/100）%s\n",
                (unsigned long long)e->addr, e->chosen_name,
                np_dc7_source_name(e->chosen_source), e->chosen_conf,
                e->conflict ? " [命名冲突]" : "");
        for (j = 0; j < e->nevidence && j < NP_DC7_MAX_ALIASES; j++) {
            const np_dc7_evidence_t *ev = &e->ev[j];
            appendf(out, cap, &used, "    - %s · %s · %d/100%s\n",
                    ev->name, np_dc7_source_name(ev->source), ev->conf,
                    ev->candidate ? " · 候选" : "");
        }
    }
    appendf(out, cap, &used, "\n## 要求\n只输出候选名清单（每行 0xADDR NAME [kind] [ai]），不确定就跳过；不得声称已还原。");
    return (int)used;
}

int np_dc7_apply_ai_names(np_dc7_result_t *r, const char *ai_text)
{
    const char *p;
    int added = 0;
    if (!r || !ai_text) return -1;
    p = ai_text;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        char line[NP_DC7_MAX_SOURCE * 2];
        np_dc7_evidence_t ev;
        np_dc7_entry_t *e;
        if (len >= sizeof line) len = sizeof line - 1;
        memcpy(line, p, len);
        line[len] = '\0';
        if (parse_name_line(line, &ev)) {
            /* AI 回填恒为 L2 候选（即便文本写 dwarf/pdb 也不提权） */
            ev.source = NP_DC7_SRC_AI_CUSTOM;
            ev.conf = 45;
            ev.candidate = true;
            scpy(ev.detail, sizeof ev.detail, "AI candidate alias");
            e = entry_for_addr_mut(r, ev.addr);
            if (e && add_evidence(e, &ev)) added++;
        }
        if (!eol) break;
        p = eol + 1;
    }
    if (added > 0) {
        int i;
        r->ai_used = true;
        r->nconflicts = 0;
        for (i = 0; i < r->nentries && i < NP_DC7_MAX_ENTRIES; i++)
            if (r->entries[i].conflict) r->nconflicts++;
    }
    return added;
}

const np_dc7_entry_t *np_dc7_entry_for_addr(const np_dc7_result_t *r, uint64_t addr)
{
    int i;
    if (!r) return NULL;
    for (i = 0; i < r->nentries && i < NP_DC7_MAX_ENTRIES; i++)
        if (r->entries[i].addr == addr) return &r->entries[i];
    return NULL;
}

const np_dc7_entry_t *np_dc7_entry_for_name(const np_dc7_result_t *r, const char *name)
{
    int i, j;
    if (!r || !name) return NULL;
    for (i = 0; i < r->nentries && i < NP_DC7_MAX_ENTRIES; i++) {
        const np_dc7_entry_t *e = &r->entries[i];
        if (strcmp(e->chosen_name, name) == 0) return e;
        for (j = 0; j < e->nevidence && j < NP_DC7_MAX_ALIASES; j++)
            if (strcmp(e->ev[j].name, name) == 0) return e;
    }
    return NULL;
}

int np_dc7_render(const np_dc7_result_t *r, char *out, size_t cap)
{
    size_t used = 0;
    int i;
    if (!r || !out || cap == 0) return -1;
    appendf(out, cap, &used, "# DC7 符号与调试信息融合（强证据优先）\n\n");
    appendf(out, cap, &used, "- 来源：%s\n", r->source);
    appendf(out, cap, &used, "- 条目：%d · 命名冲突：%d · 调试名导入：%d（跳过 %d）%s · AI 参与：%s\n",
            r->nentries, r->nconflicts, r->nimported, r->nskipped,
            r->truncated ? " · 已截断" : "", r->ai_used ? "是" : "否");
    appendf(out, cap, &used, "\n> 诚实边界：%s\n", r->note);
    appendf(out, cap, &used, "\n仲裁规则：L1 已有符号/DWARF/PDB 恒优先（同级 PDB > DWARF > symtab > 外部）；"
                             "AI 命名仅作候选别名并列保留，不覆盖、不写回符号表。每条证据带来源与置信度。\n");
    for (i = 0; i < r->nentries && i < NP_DC7_MAX_ENTRIES; i++) {
        const np_dc7_entry_t *e = &r->entries[i];
        int j;
        appendf(out, cap, &used, "\n## 0x%llX → %s\n",
                (unsigned long long)e->addr, e->chosen_name);
        appendf(out, cap, &used, "- 选用：%s（%s，%d/100）%s\n",
                e->chosen_name, np_dc7_source_name(e->chosen_source), e->chosen_conf,
                e->conflict ? " · ⚠ 存在命名冲突" : "");
        appendf(out, cap, &used, "\n**证据链（来源 / 置信度并列）**：\n");
        for (j = 0; j < e->nevidence && j < NP_DC7_MAX_ALIASES; j++) {
            const np_dc7_evidence_t *ev = &e->ev[j];
            appendf(out, cap, &used, "- %s · **%s** · %d/100 · %s%s\n",
                    ev->name, np_dc7_source_name(ev->source), ev->conf, ev->detail,
                    ev->candidate ? " · 候选·待确认" : " · L1 工具结论");
        }
    }
    return (int)used;
}
