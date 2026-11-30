/* np_b6.c — B6 文本补全升级（实现）. 见 np_b6.h. */
#include "np_b6.h"

#include <stdio.h>
#include <string.h>

/* ---------------- 段与 tabstop ---------------- */
int np_b6_segment_count(const char *text)
{
    int n = 0;
    const char *p;
    if (!text || !*text) return 0;
    n = 1;
    for (p = text; *p; ++p)
        if (*p == '\n') ++n;
    return n;
}

/* 段终点：第一个 \n 或串尾 */
static const char *seg_end(const char *p)
{
    while (*p && *p != '\n') ++p;
    return p;
}

int np_b6_next_preview(const char *text, char *out, size_t cap)
{
    const char *end;
    int seg_len;
    if (!text || !*text) return -1;
    end = seg_end(text);
    seg_len = (int)(end - text);
    if (out && cap > 0) {
        int n = np_b6_strip_tabstop(text, out, cap);
        (void)seg_len;
        return n;
    }
    {
        char tmp[2 * NP_B6_MAX_PREVIEW];
        return np_b6_strip_tabstop(text, tmp, sizeof tmp);
    }
}

int np_b6_remaining(const char *text)
{
    if (!text || !*text) return 0;
    /* 剩余段数 = 总段数 - 当前段（当前段无论是否最后一段都成立）。 */
    return np_b6_segment_count(text) - 1;
}

/* 匹配 tabstop 语法：仅识别 ${n:default} 与 ${n}（带大括号）。
 * 裸 $n 不识别——正文中的 "$5"（价格）等不应被误吞。 */
static bool match_tabstop(const char *p, const char **body,
                          const char **body_end, const char **next)
{
    const char *q = p + 1;
    if (*p != '$') return false;
    if (*q != '{') return false;
    {
        const char *colon = NULL, *rb = NULL, *r;
        ++q;
        if (*q < '0' || *q > '9') return false;
        while (*q >= '0' && *q <= '9') ++q;
        if (*q == ':') { colon = q; ++q; }
        for (r = q; *r; ++r)
            if (*r == '}') { rb = r; break; }
        if (!rb) return false;
        if (body) *body = colon ? colon + 1 : q;
        if (body_end) *body_end = rb;
        if (next) *next = rb + 1;
        return true;
    }
}

bool np_b6_has_tabstop(const char *seg)
{
    const char *p;
    if (!seg) return false;
    for (p = seg; *p; ++p)
        if (*p == '$' && match_tabstop(p, NULL, NULL, NULL)) return true;
    return false;
}

int np_b6_strip_tabstop(const char *seg, char *out, size_t cap)
{
    size_t j = 0;
    const char *p = seg;
    if (!seg) return -1;
    if (!out || cap == 0) {
        /* 只测长度：走一个栈缓冲算一遍 */
        char tmp[2 * NP_B6_MAX_PREVIEW];
        return np_b6_strip_tabstop(seg, tmp, sizeof tmp);
    }
    while (*p) {
        const char *body, *bend, *next;
        if (*p == '$' && match_tabstop(p, &body, &bend, &next)) {
            if (!(bend > body)) {       /* $n 无默认文本：直接跳过 */
                p = next;
                continue;
            }
            for (; body < bend && j + 1 < cap; ++body) out[j++] = *body;
            p = next;
            continue;
        }
        if (*p == '\n' || *p == '\r') break;   /* 只剥离当前段 */
        if (j + 1 < cap) out[j++] = *p;
        ++p;
    }
    out[j] = '\0';
    return (int)j;
}

/* ---------------- 来源指示 ---------------- */
int np_b6_source_line(const np_b6_source_t *src, char *out, size_t cap)
{
    if (!out || cap == 0) return 0;
    if (!src) {
        (void)snprintf(out, cap, "AI 补全 · 候选 · 未确认（来源未提供）");
        return (int)strlen(out);
    }
    if (src->ai_used)
        (void)snprintf(out, cap, "AI 生成 · 候选 · 未确认 · 服务：%s · 模型：%s",
                       src->backend[0] ? src->backend : "未知",
                       src->model[0] ? src->model : "未知");
    else
        (void)snprintf(out, cap, "本地补全 · 候选 · 未确认 · %s",
                       src->backend[0] ? src->backend : "内置");
    return (int)strlen(out);
}

/* ---------------- 失败退避 ---------------- */
int np_b6_backoff_delay(int base_delay, int fail_streak)
{
    int d, k;
    if (base_delay < 1) base_delay = 1;
    if (fail_streak < 3) return base_delay;
    d = base_delay;
    for (k = 0; k < fail_streak - 2 && k < 3; ++k) d *= 2;
    if (d > base_delay * 8) d = base_delay * 8;
    return d < 1 ? 1 : d;
}
