/* np_texthex.c — H5: 文本 ↔ Hex 联动上下文（实现）. */
#include "np_texthex.h"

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
        *used = cap - 1; out[*used] = '\0'; return false;
    }
    *used += (size_t)n;
    return true;
}

static bool is_print(unsigned char c)
{
    return c >= 0x20 && c < 0x7f;
}

/* ---------- 名称 ---------- */
const char *np_th_dir_name(np_th_dir_t d)
{
    switch (d) {
        case NP_TH_HEX_TO_TEXT: return "Hex→文本（解释/翻译）";
        case NP_TH_TEXT_TO_HEX: return "文本→Hex（定位字节）";
        default:                return "未知";
    }
}

const char *np_th_task_name(np_th_task_t t)
{
    switch (t) {
        case NP_TH_TASK_EXPLAIN:   return "解释";
        case NP_TH_TASK_TRANSLATE: return "翻译";
        default:                   return "解释";
    }
}

const char *np_th_status_name(np_th_status_t s)
{
    switch (s) {
        case NP_TH_OK:            return "OK";
        case NP_TH_ERR_ARG:       return "参数错误";
        case NP_TH_ERR_FULL:      return "容量不足";
        case NP_TH_ERR_NOSEL:     return "无有效选区/无可打印串/无命中";
        case NP_TH_ERR_BACKEND:   return "AI 后端失败";
        default:                  return "未知状态";
    }
}

/* ---------- 字节上限硬约束 ---------- */
size_t np_th_clamp(size_t sel_off, size_t sel_len, size_t file_len,
                   size_t cap_hint, bool *truncated, size_t *trunc_at)
{
    size_t cap, avail, send;
    /* 可用字节：不越过文件尾部 */
    if (sel_off >= file_len) {
        if (truncated) *truncated = (sel_len > 0);
        if (trunc_at) *trunc_at = sel_off;
        return 0;
    }
    avail = file_len - sel_off;
    if (sel_len > avail) sel_len = avail;

    cap = cap_hint > 0 ? cap_hint : NP_TH_DEFAULT_CAP;
    /* 向下对齐到 16 字节行边界；不足 16 则为 0（不发送整行）。 */
    cap -= (cap % 16);
    if (cap == 0) cap = 16;

    send = sel_len < cap ? sel_len : cap;
    if (truncated) *truncated = (send < sel_len);
    if (trunc_at) *trunc_at = (send < sel_len) ? (sel_off + send) : SIZE_MAX;
    return send;
}

/* ---------- 可打印串提取 ---------- */
int np_th_extract_strings(const uint8_t *data, size_t sel_off, size_t send,
                          int min_print, np_th_string_t *out, int max)
{
    size_t i = 0, run = 0, run_start = 0;
    int n = 0;
    if (!data || !out || max <= 0) return 0;
    if (min_print < 1) min_print = NP_TH_MIN_PRINT;

    while (i < send) {
        unsigned char c = data[sel_off + i];
        if (is_print(c)) {
            if (run == 0) run_start = i;
            run++;
            i++;
            continue;
        }
        /* run 结束 */
        if (run >= (size_t)min_print && n < max) {
            size_t take = run < NP_TH_STR_CAP - 1 ? run : NP_TH_STR_CAP - 1;
            out[n].offset = sel_off + run_start;
            out[n].length = run;
            memcpy(out[n].text, data + sel_off + run_start, take);
            out[n].text[take] = '\0';
            n++;
        }
        run = 0;
        i++;
    }
    if (run >= (size_t)min_print && n < max) {
        size_t take = run < NP_TH_STR_CAP - 1 ? run : NP_TH_STR_CAP - 1;
        out[n].offset = sel_off + run_start;
        out[n].length = run;
        memcpy(out[n].text, data + sel_off + run_start, take);
        out[n].text[take] = '\0';
        n++;
    }
    return n;
}

/* ---------- 清洗 ---------- */
void np_th_sanitize(const char *in, char *out, size_t cap)
{
    size_t o = 0;
    if (!out || cap == 0) return;
    if (!in) { out[0] = '\0'; return; }
    for (size_t i = 0; in[i] && o + 1 < cap; i++) {
        unsigned char c = (unsigned char)in[i];
        if (c < 0x20 && c != '\n' && c != '\r' && c != '\t') continue;
        if (c == 0x7f) continue;
        out[o++] = (char)c;
    }
    out[o] = '\0';
}

/* ---------- 上下文包 ---------- */
int np_th_build_context_hex2text(const uint8_t *data, size_t sel_off, size_t send,
                                 const np_th_string_t *strings, int nstrings,
                                 bool truncated, size_t trunc_at,
                                 np_th_task_t task, const char *source,
                                 char *out, size_t cap)
{
    size_t used = 0;
    size_t i, hexn;
    if (!data || !out || cap == 0) return -1;
    if (!appendf(out, cap, &used,
        "任务：把下面从二进制选区提取出的可打印字符串%s成可读自然语言。\n"
        "要求：只依据选区内容，不臆造未出现的字段/协议/语义；"
        "输出候选·待确认，默认只读，供人工审查。\n",
        np_th_task_name(task)))
        return -1;
    if (!appendf(out, cap, &used,
        "来源：%s · 选区起点：0x%llX · 分析字节：%llu\n",
        source && source[0] ? source : "(未命名)",
        (unsigned long long)sel_off, (unsigned long long)send))
        return -1;
    if (truncated &&
        !appendf(out, cap, &used,
                 "注意：选区已按字节上限在 0x%llX 处截断，后续字节未分析。\n",
                 (unsigned long long)trunc_at))
        return -1;

    if (!appendf(out, cap, &used, "可打印串（共 %d 条）：\n", nstrings))
        return -1;
    for (i = 0; i < (size_t)nstrings; i++) {
        if (!appendf(out, cap, &used, "  @0x%llX [%llu 字节] %s\n",
                     (unsigned long long)strings[i].offset,
                     (unsigned long long)strings[i].length, strings[i].text))
            return -1;
    }

    hexn = send < 256 ? send : 256;
    if (!appendf(out, cap, &used, "选区 hex 摘要（前 %llu 字节）：\n",
                 (unsigned long long)hexn)) return -1;
    for (i = 0; i < hexn; i++) {
        if (!appendf(out, cap, &used, "%02X%s", data[sel_off + i],
                     (i + 1) % 16 == 0 ? "\n" : " ")) return -1;
    }
    if (hexn % 16 != 0 && !appendf(out, cap, &used, "\n")) return -1;
    return (int)used;
}

/* ---------- Hex→Text 内置保守生成 ---------- */
np_th_status_t np_th_hex2text_builtin(const uint8_t *data, size_t sel_off,
                                      size_t sel_len, size_t file_len,
                                      size_t cap_hint, np_th_task_t task,
                                      const char *source, np_th_result_t *out)
{
    bool truncated;
    size_t trunc_at, send, used = 0;
    int i;

    if (!data || !out || file_len == 0) return NP_TH_ERR_ARG;
    memset(out, 0, sizeof(*out));

    send = np_th_clamp(sel_off, sel_len, file_len, cap_hint, &truncated, &trunc_at);
    if (send == 0) return NP_TH_ERR_NOSEL;

    out->dir = NP_TH_HEX_TO_TEXT;
    out->task = task;
    scpy(out->source, sizeof(out->source), source && source[0] ? source : "(当前文档)");
    out->sel_off = sel_off;
    out->sel_len = sel_len;
    out->sent_bytes = send;
    out->truncated = truncated;
    out->trunc_at = trunc_at;
    out->candidate = true;
    out->readonly = true;
    out->conf = 45;

    out->nstrings = np_th_extract_strings(data, sel_off, send, NP_TH_MIN_PRINT,
                                          out->strings, NP_TH_MAX_STRINGS);
    if (out->nstrings == 0) {
        scpy(out->note, sizeof(out->note),
             "选区内未发现长度≥3 的连续可打印 ASCII 串；可能为压缩/加密/纯二进制数据。");
    } else {
        scpy(out->note, sizeof(out->note),
             "仅按连续可打印 ASCII 切分；语义/语言/编码未识别，需人工确认。");
    }

    if (!appendf(out->explanation, sizeof(out->explanation), &used,
        "# 候选%s（内置启发式，非权威解释）\n\n"
        "从选区 0x%llX 起 %llu 字节中，提取 %d 段连续可打印串：\n\n",
        np_th_task_name(task), (unsigned long long)sel_off,
        (unsigned long long)send, out->nstrings))
        return NP_TH_ERR_FULL;

    for (i = 0; i < out->nstrings; i++) {
        const np_th_string_t *s = &out->strings[i];
        if (!appendf(out->explanation, sizeof(out->explanation), &used,
                     "- @0x%llX  「%s」\n",
                     (unsigned long long)s->offset, s->text))
            return NP_TH_ERR_FULL;
    }
    if (truncated &&
        !appendf(out->explanation, sizeof(out->explanation), &used,
                 "\n> 选区已按字节上限在 0x%llX 截断，剩余字节未纳入分析。\n",
                 (unsigned long long)trunc_at))
        return NP_TH_ERR_FULL;
    if (!appendf(out->explanation, sizeof(out->explanation), &used,
                 "\n候选·待确认 · 默认只读 · 语义需人工核对。"))
        return NP_TH_ERR_FULL;

    return NP_TH_OK;
}

/* ---------- Hex→Text 注入 AI 生成 ---------- */
np_th_status_t np_th_hex2text_external(const uint8_t *data, size_t sel_off,
                                       size_t sel_len, size_t file_len,
                                       size_t cap_hint, np_th_task_t task,
                                       const char *source,
                                       np_th_interpret_fn fn, void *user,
                                       np_th_result_t *out)
{
    char raw[NP_TH_MAX_CTX];
    char clean[NP_TH_MAX_RESULT];
    bool truncated;
    size_t trunc_at, send, used = 0;

    if (!data || !fn || !out || file_len == 0) return NP_TH_ERR_ARG;
    memset(out, 0, sizeof(*out));
    memset(raw, 0, sizeof(raw));

    send = np_th_clamp(sel_off, sel_len, file_len, cap_hint, &truncated, &trunc_at);
    if (send == 0) return NP_TH_ERR_NOSEL;

    out->nstrings = np_th_extract_strings(data, sel_off, send, NP_TH_MIN_PRINT,
                                          out->strings, NP_TH_MAX_STRINGS);
    if (np_th_build_context_hex2text(data, sel_off, send,
                                     out->strings, out->nstrings,
                                     truncated, trunc_at, task, source,
                                     raw, sizeof raw) < 0)
        return NP_TH_ERR_FULL;
    if (!fn(raw, clean, sizeof clean, user)) return NP_TH_ERR_BACKEND;
    np_th_sanitize(clean, clean, sizeof clean);
    if (!clean[0]) return NP_TH_ERR_BACKEND;

    out->dir = NP_TH_HEX_TO_TEXT;
    out->task = task;
    scpy(out->source, sizeof(out->source), source && source[0] ? source : "(当前文档)");
    out->sel_off = sel_off;
    out->sel_len = sel_len;
    out->sent_bytes = send;
    out->truncated = truncated;
    out->trunc_at = trunc_at;
    out->candidate = true;
    out->readonly = true;
    out->conf = 50;
    scpy(out->note, sizeof(out->note),
         "AI 后端输出视为不可信；已剥离控制字符。语义正确性由后端与人工审查负责。");

    if (!appendf(out->explanation, sizeof(out->explanation), &used,
        "# 候选%s（注入 AI 后端，未经人工确认）\n\n"
        "来源：%s · 选区 0x%llX · 分析 %llu 字节 · 提取 %d 段可打印串",
        np_th_task_name(task), out->source,
        (unsigned long long)sel_off, (unsigned long long)send, out->nstrings))
        return NP_TH_ERR_FULL;
    if (truncated &&
        !appendf(out->explanation, sizeof(out->explanation), &used,
                 " · 于 0x%llX 截断", (unsigned long long)trunc_at))
        return NP_TH_ERR_FULL;
    if (!appendf(out->explanation, sizeof(out->explanation), &used,
                 "\n\n%s", clean))
        return NP_TH_ERR_FULL;
    return NP_TH_OK;
}

/* ---------- Text→Hex 定位 ---------- */
np_th_status_t np_th_text2hex(const uint8_t *data, size_t file_len,
                              const uint8_t *needle, size_t needle_len,
                              size_t cap_hint, const char *source,
                              np_th_result_t *out)
{
    bool truncated;
    size_t trunc_at, send, i;

    if (!data || !needle || !out || file_len == 0 || needle_len == 0)
        return NP_TH_ERR_ARG;
    memset(out, 0, sizeof(*out));

    /* needle 同样受字节上限硬约束 */
    send = np_th_clamp(0, needle_len, needle_len, cap_hint, &truncated, &trunc_at);
    if (send == 0) return NP_TH_ERR_NOSEL;
    if (send > file_len) return NP_TH_ERR_NOSEL;

    out->dir = NP_TH_TEXT_TO_HEX;
    out->task = NP_TH_TASK_EXPLAIN;
    scpy(out->source, sizeof(out->source), source && source[0] ? source : "(文本选区)");
    out->sel_off = 0;
    out->sel_len = needle_len;
    out->sent_bytes = send;
    out->truncated = truncated;
    out->trunc_at = truncated ? send : SIZE_MAX;
    out->candidate = true;
    out->readonly = true;
    out->conf = 60;  /* 字节精确匹配，置信度较高，但仍标候选 */
    scpy(out->note, sizeof(out->note),
         "按 UTF-8 原样字节精确匹配；未尝试 UTF-16/区域编码。命中可回跳 hex 复核。");

    /* 逐字节滑窗查找所有出现（含重叠） */
    for (i = 0; i + send <= file_len && out->nhits < NP_TH_MAX_HITS; i++) {
        if (data[i] == needle[0] &&
            memcmp(data + i, needle, send) == 0) {
            out->hits[out->nhits].offset = i;
            out->hits[out->nhits].length = send;
            out->nhits++;
        }
    }
    if (out->nhits == 0) return NP_TH_ERR_NOSEL;
    return NP_TH_OK;
}

/* ---------- 渲染 ---------- */
int np_th_render(const np_th_result_t *r, char *out, size_t cap)
{
    size_t used = 0;
    int i;
    if (!r || !out || cap == 0) return -1;
    out[0] = '\0';
    if (!appendf(out, cap, &used,
        "# H5 文本↔Hex 联动报告\n\n"
        "- 方向：%s\n"
        "- 来源：%s\n"
        "- 选区：0x%llX（原始 %llu 字节 · 分析 %llu 字节）\n"
        "- 字节上限：%s\n"
        "- 置信度：%d/100（保守）\n"
        "- 状态：候选·待确认 · 默认只读\n\n"
        "## 诚实说明\n%s\n\n",
        np_th_dir_name(r->dir), r->source,
        (unsigned long long)r->sel_off, (unsigned long long)r->sel_len,
        (unsigned long long)r->sent_bytes,
        r->truncated ? "已按 16 字节行边界截断并标注" : "未触发（选区在限内）",
        r->conf, r->note[0] ? r->note : "—"))
        return -1;

    if (r->dir == NP_TH_HEX_TO_TEXT) {
        if (!appendf(out, cap, &used,
            "## 可打印串（%d 条）\n", r->nstrings)) return -1;
        for (i = 0; i < r->nstrings; i++) {
            if (!appendf(out, cap, &used, "- @0x%llX [%lluB] %s\n",
                         (unsigned long long)r->strings[i].offset,
                         (unsigned long long)r->strings[i].length,
                         r->strings[i].text)) return -1;
        }
        if (!appendf(out, cap, &used,
            "\n## 候选%s\n%s\n", np_th_task_name(r->task),
            r->explanation[0] ? r->explanation : "—")) return -1;
    } else {
        if (!appendf(out, cap, &used,
            "## 定位命中（%d 处）\n", r->nhits)) return -1;
        for (i = 0; i < r->nhits; i++) {
            if (!appendf(out, cap, &used, "- 0x%llX（%llu 字节）\n",
                         (unsigned long long)r->hits[i].offset,
                         (unsigned long long)r->hits[i].length)) return -1;
        }
    }
    return (int)used;
}
