/* np_b4diag.c — B4: 诊断 → 修复闭环（实现）.
 *
 * 纯 C99 / UI-free / 只读。只做「多来源诊断聚合 + 修复候选构造」，
 * 不联网、不 spawn、不改任何文件；写回由现有 ai_apply / 补丁审查负责。
 */
#include "np_b4diag.h"

#include <ctype.h>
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

/* 折叠控制字符为空格，保留可打印 ASCII 与 UTF-8 高位字节（>=0x80）。 */
static void sanitize(char *dst, size_t cap, const char *src)
{
    size_t i = 0;
    const char *p;
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    for (p = src; *p && i + 1 < cap; ++p) {
        unsigned char c = (unsigned char)*p;
        if (c >= 0x20 && c != 0x7f) dst[i++] = (char)c;
        else if (c == '\n' || c == '\r' || c == '\t') {
            if (i + 1 < cap) dst[i++] = ' ';
        }
    }
    dst[i] = '\0';
}

static char *skip_ws(char *p)
{
    while (*p && isspace((unsigned char)*p)) ++p;
    return p;
}

static void rtrim(char *s)
{
    size_t n;
    if (!s) return;
    n = strlen(s);
    while (n && isspace((unsigned char)s[n - 1])) s[--n] = '\0';
}

/* 大小写不敏感匹配 token：要求前后都是边界（非字母数字），
 * 命中后返回 token 起点指针，并把 token 长度写入 tok_len。 */
static const char *find_sev_token(const char *s, const char *word, size_t *tok_len)
{
    size_t wl = strlen(word);
    const char *p;
    for (p = s; *p; ++p) {
        size_t i;
        if (p > s && (isalnum((unsigned char)p[-1]) || p[-1] == '_')) continue;
        for (i = 0; i < wl; ++i) {
            if (tolower((unsigned char)p[i]) != tolower((unsigned char)word[i])) break;
        }
        if (i == wl) {
            char after = p[wl];
            if (after == '\0' || after == ':' || after == ' ' ||
                after == '\t' || after == '(' || ispunct((unsigned char)after)) {
                if (tok_len) *tok_len = wl;
                return p;
            }
        }
    }
    return NULL;
}

/* 判断严重度：返回 true 并设置 sev / token 位置与长度。 */
static bool detect_severity(const char *line, np_b4_severity_t *sev,
                            const char **tok, size_t *tok_len)
{
    static const struct { const char *w; np_b4_severity_t s; } words[] = {
        { "fatal",   NP_B4_SEV_ERROR },
        { "error",   NP_B4_SEV_ERROR },
        { "\xe9\x94\x99\xe8\xaf\xaf", NP_B4_SEV_ERROR }, /* 错误 */
        { "warning", NP_B4_SEV_WARNING },
        { "warn",    NP_B4_SEV_WARNING },
        { "\xe8\xad\xa6\xe5\x91\x8a", NP_B4_SEV_WARNING }, /* 警告 */
        { "info",    NP_B4_SEV_INFO },
        { "note",    NP_B4_SEV_INFO },
        { "\xe6\x8f\x90\xe7\xa4\xba", NP_B4_SEV_INFO }, /* 提示 */
        { "hint",    NP_B4_SEV_HINT }
    };
    size_t i;
    for (i = 0; i < sizeof words / sizeof words[0]; ++i) {
        size_t len = 0;
        const char *t = find_sev_token(line, words[i].w, &len);
        if (t) {
            *sev = words[i].s;
            *tok = t;
            *tok_len = len;
            return true;
        }
    }
    return false;
}

/* 从字符串左侧解析位置，成功返回 true；after（可选）输出位置段之后的
 * 消息起点，便于「搜索结果」分支直接取消息，避免消息内冒号干扰。
 * 支持：
 *   POSIX  file.c:12:5: msg / file.c:12: msg （含 Windows 盘符 C:\a\b.c:12）
 *   MSVC   file(12,5): msg  / file(12): msg
 * line/col 为 1-based；行号/列号必须纯数字且 >0，非法判为无位置。 */
static bool parse_position(const char *s, char *file, size_t file_cap,
                           int *line, int *col, const char **after)
{
    const char *p = s, *q, *fend;
    char *endp = NULL;
    long ln, cl = 0;
    size_t flen;
    if (!s || !*s) return false;

    /* ---- MSVC: file(line[,col]): ---- */
    q = strchr(s, '(');
    if (q) {
        const char *close = strchr(q + 1, ')');
        if (close && close > q + 1) {
            fend = q;
            ln = strtol(q + 1, &endp, 10);
            if (endp > q + 1 && ln > 0) {
                if (*endp == ',') {
                    char *e2 = NULL;
                    cl = strtol(endp + 1, &e2, 10);
                    if (e2 > endp + 1 && cl > 0) endp = e2;
                    else cl = 0;
                }
                if (endp == close) {   /* 数字段必须正好结束于 ')' */
                    flen = (size_t)(fend - s);
                    if (flen == 0 || flen >= file_cap) return false;
                    memcpy(file, s, flen);
                    file[flen] = '\0';
                    *line = (int)ln;
                    *col = (int)cl;
                    if (after) {
                        p = close + 1;
                        if (*p == ':') ++p;
                        while (*p == ' ' || *p == '\t') ++p;
                        *after = p;
                    }
                    return true;
                }
            }
        }
    }

    /* ---- POSIX: file:line[:col]: ---- */
    p = s;
    if (p[0] && p[1] == ':' && (p[2] == '\\' || p[2] == '/')) p += 2; /* 盘符 */
    q = strchr(p, ':');
    if (!q || q == p) return false;
    fend = q;
    ln = strtol(q + 1, &endp, 10);
    if (endp <= q + 1 || ln <= 0) return false;
    if (*endp != ':' && *endp != '\0' && !isspace((unsigned char)*endp)) return false;
    cl = 0;
    q = endp;
    if (*q == ':') {
        char *e2 = NULL;
        long c2 = strtol(q + 1, &e2, 10);
        if (e2 > q + 1 && c2 > 0 &&
            (*e2 == ':' || *e2 == '\0' || isspace((unsigned char)*e2))) {
            cl = c2;
            q = e2;
        }
    }
    flen = (size_t)(fend - s);
    if (flen == 0 || flen >= file_cap) return false;
    memcpy(file, s, flen);
    file[flen] = '\0';
    *line = (int)ln;
    *col = (int)cl;
    if (after) {
        p = q;
        if (*p == ':') ++p;
        while (*p == ' ' || *p == '\t') ++p;
        *after = p;
    }
    return true;
}

/* 从 message 尾部剥掉 GCC 的 [-Wflag] 作为 code；返回是否剥出。 */
static bool extract_trailing_code(char *msg, size_t msg_cap, char *code, size_t code_cap)
{
    size_t n;
    if (!msg) return false;
    n = strlen(msg);
    if (n >= 4 && msg[n - 1] == ']' && msg[n - 2] != '\0') {
        size_t lb = n - 2;
        while (lb > 0 && msg[lb] != '[') --lb;
        if (msg[lb] == '[' && lb + 1 < n - 1) {
            size_t len = n - 1 - (lb + 1);
            if (len > 0 && len < (size_t)code_cap) {
                memcpy(code, msg + lb + 1, len);
                code[len] = '\0';
                msg[lb] = '\0';
                rtrim(msg);
                (void)msg_cap;
                return true;
            }
        }
    }
    return false;
}

/* 从 severity token 之后提取 MSVC 错误码（形如 C1234: / E1234:）。 */
static void extract_leading_code(const char *after_sev, char *code, size_t code_cap)
{
    const char *p;
    size_t i = 0;
    if (!after_sev || !*after_sev) return;
    p = skip_ws((char *)after_sev);
    if (!(isalpha((unsigned char)*p) || *p == '-')) return;
    for (; p[i] && i + 1 < code_cap; ++i) {
        if (isalnum((unsigned char)p[i]) || p[i] == '-') continue;
        break;
    }
    if (p[i] == ':' && i > 0) {
        memcpy(code, p, i);
        code[i] = '\0';
    }
}

/* ---- 状态名 ---- */
const char *np_b4_status_name(np_b4_status_t s)
{
    switch (s) {
    case NP_B4_OK:        return "OK";
    case NP_B4_ERR_ARG:   return "ERR_ARG";
    case NP_B4_ERR_FULL:  return "ERR_FULL";
    case NP_B4_ERR_PARSE: return "ERR_PARSE";
    case NP_B4_ERR_NOFIX: return "ERR_NOFIX";
    }
    return "?";
}

const char *np_b4_severity_name(np_b4_severity_t s)
{
    switch (s) {
    case NP_B4_SEV_ERROR:   return "error";
    case NP_B4_SEV_WARNING: return "warning";
    case NP_B4_SEV_INFO:    return "info";
    case NP_B4_SEV_HINT:    return "hint";
    }
    return "?";
}

const char *np_b4_source_kind_name(np_b4_source_kind_t k)
{
    switch (k) {
    case NP_B4_SRC_COMPILE: return "compile";
    case NP_B4_SRC_SYNTAX:  return "syntax";
    case NP_B4_SRC_SEARCH:  return "search";
    case NP_B4_SRC_LINT:    return "lint";
    case NP_B4_SRC_AI:      return "ai";
    case NP_B4_SRC_UNKNOWN: return "unknown";
    }
    return "?";
}

/* ---- 初始化 ---- */
void np_b4_result_init(np_b4_result_t *r)
{
    if (!r) return;
    memset(r, 0, sizeof(*r));
    scpy(r->note, sizeof r->note,
         "候选·只读：诊断来自文本导入，未自动修改任何文件；修复须人工确认后写入。");
}

void np_b4_fixset_init(np_b4_fixset_t *f)
{
    if (!f) return;
    memset(f, 0, sizeof(*f));
    scpy(f->note, sizeof f->note,
         "候选·只读：修复建议来自 AI 回填，未自动写入；请逐条审查后再应用。");
}

/* ---- 添加 / 去重 ---- */
static bool same_problem(const np_b4_problem_t *a, const np_b4_problem_t *b)
{
    if (a->line != b->line || a->column != b->column) return false;
    if (strcmp(a->file, b->file) != 0) return false;
    if (strcmp(a->code, b->code) != 0) return false;
    return strcmp(a->message, b->message) == 0;
}

np_b4_status_t np_b4_add(np_b4_result_t *r, np_b4_severity_t sev,
                         np_b4_source_kind_t kind, const char *file,
                         int line, int column, const char *code,
                         const char *message, const char *source)
{
    int i;
    np_b4_problem_t p;
    if (!r || !message || !*message) return NP_B4_ERR_ARG;
    memset(&p, 0, sizeof p);
    p.severity = sev;
    p.source_kind = kind;
    scpy(p.file, sizeof p.file, file ? file : "");
    p.line = line > 0 ? line : 0;
    p.column = column > 0 ? column : 0;
    scpy(p.code, sizeof p.code, code ? code : "");
    sanitize(p.message, sizeof p.message, message);
    if (!p.message[0]) return NP_B4_ERR_ARG;
    scpy(p.source, sizeof p.source, source ? source : "");
    p.has_location = (p.line > 0);
    p.candidate = true;
    p.from_ai = (kind == NP_B4_SRC_AI);
    if (!p.has_location) ++r->n_no_location;
    for (i = 0; i < r->n && i < NP_B4_MAX_PROBLEMS; ++i) {
        if (same_problem(&r->items[i], &p)) {
            ++r->n_duplicates;
            return NP_B4_OK;   /* 去重：不追加 */
        }
    }
    if (r->n >= NP_B4_MAX_PROBLEMS) {
        r->truncated = true;
        return NP_B4_ERR_FULL;
    }
    p.index = r->n;
    r->items[r->n++] = p;
    return NP_B4_OK;
}

/* 解析单行诊断日志。 */
static np_b4_status_t parse_one_line(np_b4_result_t *r, const char *line,
                                     const char *source)
{
    char buf[NP_B4_MAX_MSG + NP_B4_MAX_FILE + 64];
    char file[NP_B4_MAX_FILE];
    char code[NP_B4_MAX_CODE];
    char msg[NP_B4_MAX_MSG];
    size_t n, tok_len = 0, after_off;
    const char *sev_tok = NULL;
    np_b4_severity_t sev = NP_B4_SEV_INFO;
    np_b4_source_kind_t kind = NP_B4_SRC_COMPILE;
    bool have_sev, have_pos = false;
    int ln = 0, col = 0;

    if (!line) return NP_B4_ERR_ARG;
    n = strlen(line);
    if (n >= sizeof buf) n = sizeof buf - 1;
    memcpy(buf, line, n);
    buf[n] = '\0';
    rtrim(buf);
    if (!buf[0]) return NP_B4_ERR_PARSE;

    file[0] = '\0';
    code[0] = '\0';
    msg[0] = '\0';

    have_sev = detect_severity(buf, &sev, &sev_tok, &tok_len);

    if (have_sev) {
        /* 位置信息在 severity token 之前 */
        size_t token_off = (size_t)(sev_tok - buf);
        char prefix[NP_B4_MAX_FILE + 32];
        if (token_off >= sizeof prefix) token_off = sizeof prefix - 1;
        memcpy(prefix, buf, token_off);
        prefix[token_off] = '\0';
        rtrim(prefix);
        have_pos = parse_position(prefix, file, sizeof file, &ln, &col, NULL);

        after_off = token_off + tok_len;
        /* token 后可能有空格、MSVC 错误码、冒号 */
        {
            const char *after = buf + after_off;
            char *work;
            size_t alen;
            extract_leading_code(after, code, sizeof code);
            if (code[0]) {
                /* 跳过错误码与其后的冒号 */
                const char *q = after;
                while (isspace((unsigned char)*q)) ++q;
                q += strlen(code);
                if (*q == ':') ++q;
                after = q;
            } else {
                while (*after == ':' || isspace((unsigned char)*after)) ++after;
            }
            alen = strlen(after);
            work = (char *)after;
            extract_trailing_code(work, NP_B4_MAX_MSG, code, sizeof code);
            sanitize(msg, sizeof msg, work);
            (void)alen;
        }
        kind = NP_B4_SRC_COMPILE;
    } else {
        /* 无 severity 关键词：尝试纯位置（搜索结果 file:line: msg） */
        const char *msg_start = NULL;
        have_pos = parse_position(buf, file, sizeof file, &ln, &col, &msg_start);
        if (have_pos) {
            sanitize(msg, sizeof msg, msg_start ? msg_start : buf);
            sev = NP_B4_SEV_INFO;
            kind = NP_B4_SRC_SEARCH;
        } else {
            return NP_B4_ERR_PARSE;   /* 既无严重度也无位置：忽略 */
        }
    }

    rtrim(msg);
    if (!msg[0]) return NP_B4_ERR_PARSE;

    return np_b4_add(r, sev, kind, file, ln, col,
                     code[0] ? code : NULL, msg, source);
}

np_b4_status_t np_b4_parse_log(np_b4_result_t *r, const char *text,
                               const char *source, int *out_added)
{
    const char *cur;
    int added = 0;
    if (!r || !text) return NP_B4_ERR_ARG;
    cur = text;
    while (*cur) {
        const char *nl = strchr(cur, '\n');
        size_t len = nl ? (size_t)(nl - cur) : strlen(cur);
        char line[NP_B4_MAX_MSG + NP_B4_MAX_FILE + 64];
        if (len >= sizeof line) len = sizeof line - 1;
        memcpy(line, cur, len);
        line[len] = '\0';
        if (parse_one_line(r, line, source) == NP_B4_OK) ++added;
        if (!nl) break;
        cur = nl + 1;
    }
    if (out_added) *out_added = added;
    return added > 0 ? NP_B4_OK : NP_B4_ERR_PARSE;
}

/* ---- 排序 ---- */
static int rank(np_b4_severity_t s)
{
    switch (s) {
    case NP_B4_SEV_ERROR:   return 0;
    case NP_B4_SEV_WARNING: return 1;
    case NP_B4_SEV_INFO:    return 2;
    case NP_B4_SEV_HINT:    return 3;
    }
    return 4;
}

static bool comes_before(const np_b4_problem_t *a, const np_b4_problem_t *b)
{
    int ra = rank(a->severity), rb = rank(b->severity);
    int c;
    if (ra != rb) return ra < rb;
    c = strcmp(a->file, b->file);
    if (c != 0) return c < 0;
    if (a->line != b->line) return a->line < b->line;
    if (a->column != b->column) return a->column < b->column;
    return false;
}

void np_b4_sort(np_b4_result_t *r)
{
    int i, j;
    np_b4_problem_t key;
    if (!r || r->n < 2) return;
    /* 稳定插入排序（n <= 128） */
    for (i = 1; i < r->n; ++i) {
        key = r->items[i];
        j = i - 1;
        while (j >= 0 && comes_before(&key, &r->items[j])) {
            r->items[j + 1] = r->items[j];
            --j;
        }
        r->items[j + 1] = key;
    }
}

const np_b4_problem_t *np_b4_get(const np_b4_result_t *r, int index)
{
    if (!r || index < 0 || index >= r->n) return NULL;
    return &r->items[index];
}

/* ---- 上下文构造 ---- */
int np_b4_build_context(const np_b4_result_t *r, const np_b4_fixset_t *f,
                        char *out, size_t cap)
{
    size_t used = 0;
    int i;
    if (!r || !out || cap == 0) return -1;
    appendf(out, cap, &used,
            "以下是从编译日志/语法检查/搜索结果聚合的诊断清单。请定位出错点并给出修复建议。\n");
    appendf(out, cap, &used, "严格逐行输出，每行格式：编号|修复后文本|理由|置信度(0-100)\n");
    appendf(out, cap, &used, "编号必须是下面列出的编号；不要输出清单外的编号或代码块标记。\n\n");
    appendf(out, cap, &used, "--- 诊断清单（共 %d 条）---\n", r->n);
    for (i = 0; i < r->n && i < NP_B4_MAX_PROBLEMS; ++i) {
        const np_b4_problem_t *p = &r->items[i];
        if (p->has_location) {
            appendf(out, cap, &used, "[%d] %s %s:%d:%d %s %s\n",
                    p->index, np_b4_severity_name(p->severity),
                    p->file[0] ? p->file : "<no file>", p->line, p->column,
                    p->code[0] ? p->code : "", p->message);
        } else {
            appendf(out, cap, &used, "[%d] %s %s %s\n",
                    p->index, np_b4_severity_name(p->severity),
                    p->code[0] ? p->code : "", p->message);
        }
    }
    if (f && f->n > 0) {
        appendf(out, cap, &used, "\n--- 已有修复候选（供参考，不要重复输出相同编号）---\n");
        for (i = 0; i < f->n && i < NP_B4_MAX_FIXES; ++i) {
            const np_b4_fix_t *fx = &f->items[i];
            appendf(out, cap, &used, "[%d] 已建议：%s（理由：%s）\n",
                    fx->problem_index, fx->fixed_text, fx->reason);
        }
    }
    appendf(out, cap, &used, "\n注意：只输出修复建议文本，不解释、不写文件。\n");
    return (int)used;
}

/* ---- AI 回填解析 ---- */
np_b4_status_t np_b4_apply_ai(np_b4_fixset_t *f, const np_b4_result_t *r,
                              const char *ai_text)
{
    const char *cur;
    int added = 0;
    if (!f || !r || !ai_text) return NP_B4_ERR_ARG;
    cur = ai_text;
    while (*cur && added < NP_B4_MAX_FIXES) {
        const char *nl = strchr(cur, '\n');
        size_t len = nl ? (size_t)(nl - cur) : strlen(cur);
        char line[NP_B4_MAX_FIXTEXT + NP_B4_MAX_REASON + 64];
        char *f1, *f2, *f3;
        long idx, conf;
        char *endp = NULL;
        int pi;
        if (len >= sizeof line) len = sizeof line - 1;
        memcpy(line, cur, len);
        line[len] = '\0';
        rtrim(line);

        f1 = strchr(line, '|');
        if (!f1) { ++f->n_rejected; goto next; }
        *f1 = '\0';
        f2 = strchr(f1 + 1, '|');
        if (!f2) { ++f->n_rejected; goto next; }
        *f2 = '\0';
        f3 = strchr(f2 + 1, '|');
        if (!f3) { ++f->n_rejected; goto next; }
        *f3 = '\0';

        idx = strtol(skip_ws(line), &endp, 10);
        if (endp <= skip_ws(line) || *skip_ws(line) == '\0' || idx < 0 || idx > NP_B4_MAX_PROBLEMS) {
            ++f->n_rejected; goto next;
        }
        pi = (int)idx;
        if (!np_b4_get(r, pi)) { ++f->n_rejected; goto next; }
        {
            const char *cs = skip_ws(f3 + 1);
            conf = strtol(cs, &endp, 10);
            if (endp <= cs) conf = 50;
            if (conf < 0) conf = 0;
            if (conf > 100) conf = 100;
        }
        {
            np_b4_fix_t fx;
            memset(&fx, 0, sizeof fx);
            fx.problem_index = pi;
            sanitize(fx.fixed_text, sizeof fx.fixed_text, skip_ws(f1 + 1));
            sanitize(fx.reason, sizeof fx.reason, skip_ws(f2 + 1));
            if (!fx.fixed_text[0]) { ++f->n_rejected; goto next; }
            fx.conf = (int)conf;
            fx.candidate = true;
            fx.ai_used = true;
            f->items[f->n++] = fx;
            ++added;
        }
    next:
        if (!nl) break;
        cur = nl + 1;
    }
    if (added == 0 && f->n == 0) return NP_B4_ERR_NOFIX;
    f->ai_used = (added > 0);
    return NP_B4_OK;
}

/* ---- 渲染 ---- */
int np_b4_render(const np_b4_result_t *r, const np_b4_fixset_t *f,
                 char *out, size_t cap)
{
    size_t used = 0;
    int i;
    if (!r || !out || cap == 0) return -1;
    appendf(out, cap, &used, "# B4 诊断 → 修复闭环报告\n\n");
    appendf(out, cap, &used, "## 来源与状态\n\n");
    appendf(out, cap, &used, "- 来源标记：%s\n", r->source[0] ? r->source : "(未标注)");
    appendf(out, cap, &used, "- 诊断条数：%d（去重丢弃 %d，无位置 %d，截断 %s）\n",
            r->n, r->n_duplicates, r->n_no_location, r->truncated ? "是" : "否");
    appendf(out, cap, &used, "- AI 参与：%s\n\n", r->ai_used ? "是" : "否");
    appendf(out, cap, &used, "## 诊断清单\n\n");
    if (r->n == 0) {
        appendf(out, cap, &used, "（无诊断）\n\n");
    } else {
        appendf(out, cap, &used, "| 编号 | 严重度 | 来源 | 位置 | 码 | 消息 |\n");
        appendf(out, cap, &used, "|---|---|---|---|---|---|\n");
        for (i = 0; i < r->n && i < NP_B4_MAX_PROBLEMS; ++i) {
            const np_b4_problem_t *p = &r->items[i];
            char loc[NP_B4_MAX_FILE + 32];
            if (p->has_location) {
                snprintf(loc, sizeof loc, "%s:%d:%d",
                         p->file[0] ? p->file : "?", p->line, p->column);
            } else snprintf(loc, sizeof loc, "(无位置)");
            appendf(out, cap, &used, "| %d | %s | %s | %s | %s | %s |\n",
                    p->index, np_b4_severity_name(p->severity),
                    np_b4_source_kind_name(p->source_kind), loc,
                    p->code[0] ? p->code : "-", p->message);
        }
        appendf(out, cap, &used, "\n");
    }
    appendf(out, cap, &used, "## 修复候选\n\n");
    if (!f || f->n == 0) {
        appendf(out, cap, &used, "（无修复候选）\n\n");
    } else {
        for (i = 0; i < f->n && i < NP_B4_MAX_FIXES; ++i) {
            const np_b4_fix_t *fx = &f->items[i];
            appendf(out, cap, &used, "- 对应诊断 #%d｜置信度 %d｜%s\n",
                    fx->problem_index, fx->conf,
                    fx->ai_used ? "AI 候选（待确认）" : "规则候选（待确认）");
            appendf(out, cap, &used, "  - 修复文本：%s\n", fx->fixed_text);
            appendf(out, cap, &used, "  - 理由：%s\n", fx->reason);
        }
        appendf(out, cap, &used, "\n- 拒绝条目：%d（格式非法/编号越界）\n\n", f->n_rejected);
    }
    appendf(out, cap, &used, "## 诚实边界\n\n");
    appendf(out, cap, &used, "%s\n", r->note);
    if (f) appendf(out, cap, &used, "%s\n", f->note);
    return (int)used;
}

/* ---- 一键收集 ---- */
np_b4_status_t np_b4_collect(np_b4_result_t *r, np_b4_fixset_t *f,
                             const char *log_text, const char *source,
                             np_b4_fix_fn fix_fn, void *user)
{
    np_b4_status_t s;
    char ctx[NP_B4_MAX_CTX];
    char ai_out[NP_B4_MAX_CTX];
    if (!r) return NP_B4_ERR_ARG;
    s = np_b4_parse_log(r, log_text, source, NULL);
    if (s != NP_B4_OK) return s;
    np_b4_sort(r);
    if (!f || !fix_fn) return NP_B4_OK;
    if (np_b4_build_context(r, f, ctx, sizeof ctx) <= 0) return NP_B4_OK;
    if (!fix_fn(ctx, ai_out, sizeof ai_out, user)) return NP_B4_OK; /* fail-closed */
    (void)np_b4_apply_ai(f, r, ai_out);
    r->ai_used = (f->n > 0);
    return NP_B4_OK;
}
