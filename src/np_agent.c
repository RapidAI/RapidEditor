/* np_agent.c — C2: 本地 Agent 会话化（实现）.
 *
 * 纯 C99 / UI-free / 只读。编排「多轮消息 + 写门禁 + 变更回读」，
 * 不 spawn、不联网、不直接写用户文件（仅可选会话快照）。
 */
#include "np_agent.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 可移植文件打开：MSVC 下用 fopen_s 避开 C4996，POSIX 用 fopen。 */
static FILE *ag_fopen(const char *path, const char *mode)
{
    FILE *fp = NULL;
#ifdef _WIN32
    if (fopen_s(&fp, path, mode) != 0) return NULL;
#else
    fp = fopen(path, mode);
#endif
    return fp;
}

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

/* 清洗：保留可打印 ASCII 与 UTF-8 高位字节，控制字符折叠为空格。 */
static void sanitize(char *dst, size_t cap, const char *src, bool *truncated)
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
    if (truncated && *p) *truncated = true;
}

static void rtrim(char *s)
{
    size_t n;
    if (!s) return;
    n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\r' || s[n - 1] == '\n' ||
                 s[n - 1] == '\t' || s[n - 1] == ';')) s[--n] = '\0';
}

/* ---- 审计环形缓冲 ---- */
static void audit_push(np_ag_session_t *s, const char *action,
                       const char *path, const char *detail)
{
    np_ag_audit_t *a;
    if (!s) return;
    a = &s->audit[s->audit_head];
    scpy(a->action, sizeof a->action, action);
    scpy(a->path, sizeof a->path, path ? path : "");
    scpy(a->detail, sizeof a->detail, detail ? detail : "");
    s->audit_head = (s->audit_head + 1) % NP_AG_MAX_AUDIT;
    if (s->naudit < NP_AG_MAX_AUDIT) s->naudit++;
}

int np_ag_audit_count(const np_ag_session_t *s)
{
    return s ? s->naudit : 0;
}

const np_ag_audit_t *np_ag_audit_at(const np_ag_session_t *s, int i)
{
    if (!s || i < 0 || i >= s->naudit) return NULL;
    /* i=0 最旧 → 物理索引 = (head - naudit + i + MAX*MAX) % MAX */
    {
        int start = s->audit_head - s->naudit;
        while (start < 0) start += NP_AG_MAX_AUDIT;
        return &s->audit[(start + i) % NP_AG_MAX_AUDIT];
    }
}

/* ---- 状态名 ---- */
const char *np_ag_status_name(np_ag_status_t s)
{
    switch (s) {
    case NP_AG_OK:         return "OK";
    case NP_AG_ERR_ARG:    return "ERR_ARG";
    case NP_AG_ERR_FULL:   return "ERR_FULL";
    case NP_AG_ERR_DENIED: return "ERR_DENIED";
    case NP_AG_ERR_CANCELLED: return "ERR_CANCELLED";
    case NP_AG_ERR_STALE:  return "ERR_STALE";
    case NP_AG_ERR_IO:     return "ERR_IO";
    }
    return "?";
}

const char *np_ag_role_name(np_ag_role_t r)
{
    switch (r) {
    case NP_AG_ROLE_USER:      return "user";
    case NP_AG_ROLE_ASSISTANT: return "assistant";
    case NP_AG_ROLE_TOOL:      return "tool";
    case NP_AG_ROLE_SYSTEM:    return "system";
    }
    return "?";
}

const char *np_ag_write_state_name(np_ag_write_state_t w)
{
    switch (w) {
    case NP_AG_WRITE_PENDING:        return "pending";
    case NP_AG_WRITE_ALLOWED:        return "allowed";
    case NP_AG_WRITE_DENIED_PATH:    return "denied-path";
    case NP_AG_WRITE_DENIED_TYPE:    return "denied-type";
    case NP_AG_WRITE_DENIED_STALE:   return "denied-stale";
    }
    return "?";
}

/* ---- 会话初始化 ---- */
void np_ag_session_init(np_ag_session_t *s, const char *id, const char *backend,
                        const char *model, const char *dir)
{
    if (!s) return;
    memset(s, 0, sizeof(*s));
    scpy(s->id, sizeof s->id, id ? id : "session");
    scpy(s->backend, sizeof s->backend, backend ? backend : "manual");
    scpy(s->model, sizeof s->model, model ? model : "");
    scpy(s->dir, sizeof s->dir, dir ? dir : "");
    scpy(s->note, sizeof s->note,
         "候选·只读：会话与写请求仅为候选，落盘须经补丁审查；未 spawn/未联网。");
}

void np_ag_set_write_allow(np_ag_session_t *s, const char *list)
{
    if (!s) return;
    scpy(s->write_allow, sizeof s->write_allow, list ? list : "");
}

/* ---- 轮次 ---- */
int np_ag_begin_turn(np_ag_session_t *s)
{
    if (!s) return -1;
    if (s->cancelled) return -1;
    if (s->nturns >= NP_AG_MAX_TURNS) { s->truncated = true; return -1; }
    return ++s->nturns;
}

/* ---- 消息 ---- */
np_ag_status_t np_ag_add(np_ag_session_t *s, np_ag_role_t role,
                         const char *text, const char *tool_id)
{
    np_ag_msg_t *m;
    bool trunc = false;
    if (!s || !text || !*text) return NP_AG_ERR_ARG;
    if (s->cancelled) return NP_AG_ERR_CANCELLED;
    if (s->nmsgs >= NP_AG_MAX_MSGS) { s->truncated = true; return NP_AG_ERR_FULL; }
    m = &s->msgs[s->nmsgs++];
    memset(m, 0, sizeof *m);
    m->turn = s->nturns > 0 ? s->nturns : 1;
    m->role = role;
    sanitize(m->text, sizeof m->text, text, &trunc);
    m->truncated = trunc;
    m->candidate = (role != NP_AG_ROLE_USER);
    scpy(m->tool_id, sizeof m->tool_id, tool_id ? tool_id : "");
    if (!m->text[0]) { s->nmsgs--; return NP_AG_ERR_ARG; }
    return NP_AG_OK;
}

/* 找到当前流式 assistant 消息（最后一轮最后一条 assistant 且 streaming）。 */
static np_ag_msg_t *current_stream(np_ag_session_t *s)
{
    np_ag_msg_t *m;
    if (!s || s->nmsgs <= 0) return NULL;
    m = &s->msgs[s->nmsgs - 1];
    if (m->role == NP_AG_ROLE_ASSISTANT && m->streaming) return m;
    return NULL;
}

np_ag_status_t np_ag_push_delta(np_ag_session_t *s, const char *delta)
{
    np_ag_msg_t *m;
    size_t cur, room;
    if (!s || !delta) return NP_AG_ERR_ARG;
    if (s->cancelled) return NP_AG_ERR_CANCELLED;
    m = current_stream(s);
    if (!m) {
        np_ag_status_t st = np_ag_add(s, NP_AG_ROLE_ASSISTANT, delta, NULL);
        if (st != NP_AG_OK) return st;
        m = &s->msgs[s->nmsgs - 1];
        m->streaming = true;
        return NP_AG_OK;
    }
    cur = strlen(m->text);
    room = sizeof m->text - 1 - cur;
    if (room == 0) { s->truncated = true; m->truncated = true; return NP_AG_ERR_FULL; }
    {
        size_t i;
        for (i = 0; delta[i] && i < room; ++i) {
            unsigned char c = (unsigned char)delta[i];
            m->text[cur + i] = (c >= 0x20 && c != 0x7f) ? (char)c : ' ';
        }
        m->text[cur + i] = '\0';
        if (delta[i]) { s->truncated = true; m->truncated = true; }
    }
    return NP_AG_OK;
}

np_ag_status_t np_ag_end_stream(np_ag_session_t *s)
{
    np_ag_msg_t *m = current_stream(s);
    if (!s) return NP_AG_ERR_ARG;
    if (!m) return NP_AG_OK; /* 无流式消息，幂等 */
    m->streaming = false;
    return NP_AG_OK;
}

/* ---- 工具步骤 ---- */
np_ag_status_t np_ag_add_step(np_ag_session_t *s, const char *title,
                              const char *detail, int status)
{
    np_ag_step_t *st;
    if (!s || !title || !*title) return NP_AG_ERR_ARG;
    if (s->nsteps >= NP_AG_MAX_STEPS) { s->truncated = true; return NP_AG_ERR_FULL; }
    st = &s->steps[s->nsteps++];
    memset(st, 0, sizeof *st);
    scpy(st->title, sizeof st->title, title);
    scpy(st->detail, sizeof st->detail, detail ? detail : "");
    st->status = status < 0 ? 0 : (status > 4 ? 4 : status);
    return NP_AG_OK;
}

np_ag_status_t np_ag_set_step_status(np_ag_session_t *s, int index, int status)
{
    if (!s || index < 0 || index >= s->nsteps) return NP_AG_ERR_ARG;
    s->steps[index].status = status < 0 ? 0 : (status > 4 ? 4 : status);
    return NP_AG_OK;
}

/* ---- 写门禁 ---- */
/* 相对路径、无盘符、无 .. 穿越、非空。 */
static bool safe_relative_path(const char *path)
{
    const char *p;
    if (!path || !*path) return false;
    if (path[0] == '/' || path[0] == '\\') return false;
    if (strlen(path) > 1 && path[1] == ':') return false; /* 盘符 */
    for (p = path; *p; ++p) {
        if (*p == '\\') return false;              /* 统一用 / */
        if (p[0] == '.' && p[1] == '.' &&
            (p[2] == '/' || p[2] == '\0')) return false; /* 穿越 */
    }
    return true;
}

/* 逗号分隔前缀：任一项为路径前缀（含目录边界）即命中。 */
static bool path_in_allow(const char *list, const char *path)
{
    const char *cur = list;
    if (!list || !*list) return false;
    while (*cur) {
        const char *comma = strchr(cur, ',');
        size_t len = comma ? (size_t)(comma - cur) : strlen(cur);
        if (len > 0) {
            char prefix[NP_AG_MAX_PATH];
            if (len >= sizeof prefix) len = sizeof prefix - 1;
            memcpy(prefix, cur, len);
            prefix[len] = '\0';
            rtrim(prefix);
            if (prefix[0]) {
                size_t pl = strlen(prefix);
                bool dir_prefix = (prefix[pl - 1] == '/');
                if (strncmp(path, prefix, pl) == 0 &&
                    (dir_prefix || path[pl] == '\0' || path[pl] == '/')) return true;
            }
        }
        if (!comma) break;
        cur = comma + 1;
    }
    return false;
}

/* 敏感类型：密钥/证书/私钥，explain-only（对齐 np_filesafety 的 kDenyExt）。 */
static bool sensitive_type(const char *path)
{
    static const char *exts[] = {
        ".pem", ".key", ".pfx", ".p12", ".crt", ".cer", ".der",
        ".keystore", ".jks", ".id_rsa", ".id_ed25519"
    };
    size_t i;
    size_t n = strlen(path);
    for (i = 0; i < sizeof exts / sizeof exts[0]; ++i) {
        size_t el = strlen(exts[i]);
        if (n >= el && strcmp(path + n - el, exts[i]) == 0) return true;
    }
    return false;
}

np_ag_status_t np_ag_request_write(np_ag_session_t *s, const char *path,
                                   uint64_t base_revision,
                                   np_ag_write_t *out)
{
    np_ag_write_t *w;
    np_ag_write_state_t state = NP_AG_WRITE_PENDING;
    char reason[NP_AG_MAX_REASON];
    if (!s || !path || !*path) return NP_AG_ERR_ARG;
    if (s->cancelled) return NP_AG_ERR_CANCELLED;
    if (s->nwrites >= NP_AG_MAX_WRITES) { s->truncated = true; return NP_AG_ERR_FULL; }

    reason[0] = '\0';
    if (!safe_relative_path(path)) {
        state = NP_AG_WRITE_DENIED_PATH;
        scpy(reason, sizeof reason, "路径非相对/含盘符/含 .. 穿越");
    } else if (!path_in_allow(s->write_allow, path)) {
        state = NP_AG_WRITE_DENIED_PATH;
        scpy(reason, sizeof reason, "路径不在写白名单（空名单默认拒绝）");
    } else if (sensitive_type(path)) {
        state = NP_AG_WRITE_DENIED_TYPE;
        scpy(reason, sizeof reason, "敏感类型（密钥/证书）仅解释不写");
    }

    if (out) {
        memset(out, 0, sizeof *out);
        scpy(out->path, sizeof out->path, path);
        out->base_revision = base_revision;
        out->state = (state == NP_AG_WRITE_PENDING) ? NP_AG_WRITE_ALLOWED : state;
        out->candidate = true;
        scpy(out->reason, sizeof out->reason,
             (state == NP_AG_WRITE_PENDING) ? "门禁通过·待审查；落盘须走补丁审查" : reason);
    }
    if (state != NP_AG_WRITE_PENDING) {
        audit_push(s, "write-request", path, reason);
        return NP_AG_ERR_DENIED;
    }
    w = &s->writes[s->nwrites++];
    memset(w, 0, sizeof *w);
    scpy(w->path, sizeof w->path, path);
    w->base_revision = base_revision;
    w->seen_revision = base_revision;
    w->state = NP_AG_WRITE_ALLOWED;
    w->candidate = true;
    scpy(w->reason, sizeof w->reason, "门禁通过·待审查；落盘须走补丁审查");
    audit_push(s, "write-request", path, "allowed-pending-review");
    return NP_AG_OK;
}

np_ag_status_t np_ag_observe_change(np_ag_session_t *s, int write_index,
                                    uint64_t seen_revision, const char *summary)
{
    np_ag_write_t *w;
    char note[NP_AG_MAX_TEXT];
    if (!s || !summary || !*summary) return NP_AG_ERR_ARG;
    if (s->cancelled) return NP_AG_ERR_CANCELLED;
    if (write_index < 0 || write_index >= s->nwrites) return NP_AG_ERR_ARG;
    w = &s->writes[write_index];
    if (seen_revision != w->base_revision) {
        w->state = NP_AG_WRITE_DENIED_STALE;
        scpy(w->reason, sizeof w->reason, "回读版本与基线不一致（STALE）");
        audit_push(s, "observe", w->path, "stale-revision");
        return NP_AG_ERR_STALE;
    }
    w->seen_revision = seen_revision;
    snprintf(note, sizeof note, "file-change: %s（rev %llu）%s",
             w->path, (unsigned long long)seen_revision, summary);
    (void)np_ag_add(s, NP_AG_ROLE_TOOL, note, "file-observe");
    audit_push(s, "observe", w->path, "unchanged-revision");
    return NP_AG_OK;
}

void np_ag_cancel(np_ag_session_t *s)
{
    if (!s) return;
    if (s->cancelled) return;
    (void)np_ag_end_stream(s);
    /* 先记系统消息再置取消位：np_ag_add 在 cancelled 后会拒绝写入。 */
    (void)np_ag_add(s, NP_AG_ROLE_SYSTEM, "会话已取消（cancel）", NULL);
    s->cancelled = true;
    audit_push(s, "cancel", "", "user-cancelled");
}

/* ---- 上下文 ---- */
int np_ag_build_context(const np_ag_session_t *s, char *out, size_t cap)
{
    size_t used = 0;
    int i;
    if (!s || !out || cap == 0) return -1;
    appendf(out, cap, &used, "本地 Agent 会话（会话 %s · 后端 %s · 模型 %s）：\n",
            s->id, s->backend, s->model[0] ? s->model : "(未指定)");
    appendf(out, cap, &used, "共 %d 轮 / %d 条消息；写白名单：%s\n",
            s->nturns, s->nmsgs, s->write_allow[0] ? s->write_allow : "(空·全部拒绝)");
    appendf(out, cap, &used, "所有文件写入须经白名单门禁与版本校验，落盘须人工审查。\n\n");
    appendf(out, cap, &used, "--- 多轮消息 ---\n");
    for (i = 0; i < s->nmsgs && i < NP_AG_MAX_MSGS; ++i) {
        const np_ag_msg_t *m = &s->msgs[i];
        appendf(out, cap, &used, "[轮%d] %s%s: %s\n",
                m->turn, np_ag_role_name(m->role),
                m->tool_id[0] ? " (tool)" : "", m->text);
    }
    if (s->nsteps > 0) {
        appendf(out, cap, &used, "\n--- 工具步骤 ---\n");
        for (i = 0; i < s->nsteps && i < NP_AG_MAX_STEPS; ++i) {
            const np_ag_step_t *st = &s->steps[i];
            appendf(out, cap, &used, "- %s [%d] %s\n", st->title, st->status, st->detail);
        }
    }
    if (s->nwrites > 0) {
        appendf(out, cap, &used, "\n--- 待审查写请求 ---\n");
        for (i = 0; i < s->nwrites && i < NP_AG_MAX_WRITES; ++i) {
            const np_ag_write_t *w = &s->writes[i];
            appendf(out, cap, &used, "- %s : %s（rev %llu）%s\n",
                    w->path, np_ag_write_state_name(w->state),
                    (unsigned long long)w->base_revision, w->reason);
        }
    }
    return (int)used;
}

/* ---- 渲染 ---- */
int np_ag_render(const np_ag_session_t *s, char *out, size_t cap)
{
    size_t used = 0;
    int i;
    if (!s || !out || cap == 0) return -1;
    appendf(out, cap, &used, "# C2 本地 Agent 会话报告\n\n");
    appendf(out, cap, &used, "## 会话元信息\n\n");
    appendf(out, cap, &used, "- 会话 ID：%s\n", s->id);
    appendf(out, cap, &used, "- 后端 / 模型：%s / %s\n", s->backend,
            s->model[0] ? s->model : "(未指定)");
    appendf(out, cap, &used, "- 会话目录：%s\n", s->dir[0] ? s->dir : "(内存态)");
    appendf(out, cap, &used, "- 轮次 / 消息 / 步骤 / 写请求：%d / %d / %d / %d\n",
            s->nturns, s->nmsgs, s->nsteps, s->nwrites);
    appendf(out, cap, &used, "- 写白名单：%s\n", s->write_allow[0] ? s->write_allow : "(空·全部拒绝)");
    appendf(out, cap, &used, "- 取消态：%s · 截断：%s\n\n",
            s->cancelled ? "已取消" : "否", s->truncated ? "是" : "否");

    appendf(out, cap, &used, "## 多轮消息\n\n");
    for (i = 0; i < s->nmsgs && i < NP_AG_MAX_MSGS; ++i) {
        const np_ag_msg_t *m = &s->msgs[i];
        appendf(out, cap, &used, "- [轮%d] **%s**%s%s：%s\n",
                m->turn, np_ag_role_name(m->role),
                m->tool_id[0] ? " (" : "", m->tool_id[0] ? m->tool_id : "",
                m->text);
    }
    appendf(out, cap, &used, "\n## 工具步骤\n\n");
    if (s->nsteps == 0) appendf(out, cap, &used, "（无）\n\n");
    else for (i = 0; i < s->nsteps && i < NP_AG_MAX_STEPS; ++i) {
        const np_ag_step_t *st = &s->steps[i];
        appendf(out, cap, &used, "- %s（状态 %d）：%s\n", st->title, st->status, st->detail);
    }
    appendf(out, cap, &used, "\n## 待审查写请求\n\n");
    if (s->nwrites == 0) appendf(out, cap, &used, "（无）\n\n");
    else for (i = 0; i < s->nwrites && i < NP_AG_MAX_WRITES; ++i) {
        const np_ag_write_t *w = &s->writes[i];
        appendf(out, cap, &used, "- %s → %s（基线 rev %llu / 回读 %llu）：%s\n",
                w->path, np_ag_write_state_name(w->state),
                (unsigned long long)w->base_revision,
                (unsigned long long)w->seen_revision, w->reason);
    }
    appendf(out, cap, &used, "\n## 审计（最近 %d 条）\n\n", np_ag_audit_count(s));
    for (i = 0; i < np_ag_audit_count(s); ++i) {
        const np_ag_audit_t *a = np_ag_audit_at(s, i);
        if (a) appendf(out, cap, &used, "- %s %s %s\n", a->action, a->path, a->detail);
    }
    appendf(out, cap, &used, "\n## 诚实边界\n\n%s\n", s->note);
    return (int)used;
}

/* ---- 会话快照持久化（简单键值行，fail-closed） ---- */
/* 只持久化元信息 + 消息 + 步骤 + 写请求；审计不持久化（会话内即可）。 */
static void snapshot_path(char *out, size_t cap, const char *dir, const char *id)
{
    snprintf(out, cap, "%s/%s.session", dir ? dir : ".", id ? id : "session");
}

/* 转义：把消息文本中的 \r\n 折叠为空格后写入（单行格式）。 */
static void one_line(char *dst, size_t cap, const char *src)
{
    size_t i = 0;
    const char *p;
    if (!dst || cap == 0) return;
    for (p = src ? src : ""; *p && i + 1 < cap; ++p) {
        unsigned char c = (unsigned char)*p;
        dst[i++] = (c == '\r' || c == '\n' || c == '\t') ? ' ' : (char)c;
    }
    dst[i] = '\0';
}

np_ag_status_t np_ag_save(const np_ag_session_t *s, const char *dir)
{
    char path[NP_AG_MAX_PATH + 32];
    FILE *fp;
    int i;
    if (!s) return NP_AG_ERR_ARG;
    snapshot_path(path, sizeof path, dir ? dir : s->dir, s->id);
    fp = ag_fopen(path, "wb");
    if (!fp) return NP_AG_ERR_IO;
    fprintf(fp, "id=%s\n", s->id);
    fprintf(fp, "backend=%s\n", s->backend);
    fprintf(fp, "model=%s\n", s->model);
    fprintf(fp, "nturns=%d\n", s->nturns);
    fprintf(fp, "nmsgs=%d\n", s->nmsgs);
    fprintf(fp, "nsteps=%d\n", s->nsteps);
    fprintf(fp, "nwrites=%d\n", s->nwrites);
    fprintf(fp, "cancelled=%d\n", s->cancelled ? 1 : 0);
    fprintf(fp, "write_allow=%s\n", s->write_allow);
    for (i = 0; i < s->nmsgs && i < NP_AG_MAX_MSGS; ++i) {
        const np_ag_msg_t *m = &s->msgs[i];
        char line[NP_AG_MAX_TEXT + 64];
        one_line(line, sizeof line, m->text);
        fprintf(fp, "msg=%d|%d|%s|%s\n", m->turn, (int)m->role, m->tool_id, line);
    }
    for (i = 0; i < s->nsteps && i < NP_AG_MAX_STEPS; ++i) {
        const np_ag_step_t *st = &s->steps[i];
        fprintf(fp, "step=%d|%s|%s\n", st->status, st->title, st->detail);
    }
    for (i = 0; i < s->nwrites && i < NP_AG_MAX_WRITES; ++i) {
        const np_ag_write_t *w = &s->writes[i];
        fprintf(fp, "write=%s|%llu|%d|%s\n", w->path,
                (unsigned long long)w->base_revision, (int)w->state, w->reason);
    }
    fclose(fp);
    return NP_AG_OK;
}

np_ag_status_t np_ag_load(np_ag_session_t *s, const char *dir, const char *id)
{
    char path[NP_AG_MAX_PATH + 32];
    FILE *fp;
    char line[NP_AG_MAX_TEXT + 96];
    np_ag_session_t tmp;
    if (!s || !id || !*id) return NP_AG_ERR_ARG;
    snapshot_path(path, sizeof path, dir ? dir : "", id);
    fp = ag_fopen(path, "rb");
    if (!fp) return NP_AG_ERR_IO;
    memset(&tmp, 0, sizeof tmp);
    scpy(tmp.id, sizeof tmp.id, id);
    scpy(tmp.dir, sizeof tmp.dir, dir ? dir : "");
    scpy(tmp.note, sizeof tmp.note,
         "候选·只读：会话与写请求仅为候选，落盘须经补丁审查；未 spawn/未联网。");
    while (fgets(line, sizeof line, fp)) {
        rtrim(line);
        if (!line[0]) continue;
        if (strncmp(line, "id=", 3) == 0) scpy(tmp.id, sizeof tmp.id, line + 3);
        else if (strncmp(line, "backend=", 8) == 0) scpy(tmp.backend, sizeof tmp.backend, line + 8);
        else if (strncmp(line, "model=", 6) == 0) scpy(tmp.model, sizeof tmp.model, line + 6);
        else if (strncmp(line, "nturns=", 7) == 0) tmp.nturns = atoi(line + 7);
        else if (strncmp(line, "write_allow=", 12) == 0) scpy(tmp.write_allow, sizeof tmp.write_allow, line + 12);
        else if (strncmp(line, "cancelled=", 10) == 0) tmp.cancelled = atoi(line + 10) != 0;
        else if (strncmp(line, "msg=", 4) == 0) {
            char *p1 = strchr(line + 4, '|');
            char *p2 = p1 ? strchr(p1 + 1, '|') : NULL;
            char *p3 = p2 ? strchr(p2 + 1, '|') : NULL;
            if (p1 && p2 && p3 && tmp.nmsgs < NP_AG_MAX_MSGS) {
                np_ag_msg_t *m = &tmp.msgs[tmp.nmsgs++];
                memset(m, 0, sizeof *m);
                m->turn = atoi(line + 4);
                /* 格式 msg=turn|role|tool_id|text → p1 后是 role，p2 后是 tool_id，p3 后是 text */
                m->role = (np_ag_role_t)atoi(p1 + 1);
                *p3 = '\0'; /* 截断 tool_id 段 */
                scpy(m->tool_id, sizeof m->tool_id, p2 + 1);
                sanitize(m->text, sizeof m->text, p3 + 1, NULL);
                m->candidate = (m->role != NP_AG_ROLE_USER);
            }
        } else if (strncmp(line, "step=", 5) == 0) {
            char *p1 = strchr(line + 5, '|');
            char *p2 = p1 ? strchr(p1 + 1, '|') : NULL;
            if (p1 && p2 && tmp.nsteps < NP_AG_MAX_STEPS) {
                np_ag_step_t *st = &tmp.steps[tmp.nsteps++];
                memset(st, 0, sizeof *st);
                st->status = atoi(line + 5);
                *p2 = '\0'; /* 截断 title 段 */
                scpy(st->title, sizeof st->title, p1 + 1);
                scpy(st->detail, sizeof st->detail, p2 + 1);
            }
        } else if (strncmp(line, "write=", 6) == 0) {
            char *p1 = strchr(line + 6, '|');
            char *p2 = p1 ? strchr(p1 + 1, '|') : NULL;
            char *p3 = p2 ? strchr(p2 + 1, '|') : NULL;
            if (p1 && p2 && p3 && tmp.nwrites < NP_AG_MAX_WRITES) {
                np_ag_write_t *w = &tmp.writes[tmp.nwrites++];
                memset(w, 0, sizeof *w);
                *p1 = '\0'; /* 截断路径段，避免把 |rev|state 一起拷进 path */
                scpy(w->path, sizeof w->path, line + 6);
                *p1 = '|';
                w->base_revision = strtoull(p1 + 1, NULL, 10);
                w->state = (np_ag_write_state_t)atoi(p2 + 1);
                scpy(w->reason, sizeof w->reason, p3 + 1);
                w->seen_revision = w->base_revision;
                w->candidate = true;
            }
        }
    }
    fclose(fp);
    if (tmp.nmsgs == 0 && tmp.nturns == 0) return NP_AG_ERR_IO; /* 空/坏文件 fail-closed */
    *s = tmp;
    return NP_AG_OK;
}
