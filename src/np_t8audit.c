/* np_t8audit.c — T8 审计、许可与回滚（实现）. 见 np_t8audit.h. */
#include "np_t8audit.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
/* fopen 在 MSVC /W4 下触发 C4996；用 fopen_s 包装（与 np_agent.c 一致）。 */
static FILE *t8_fopen(const char *path, const char *mode)
{
    FILE *fp = NULL;
    if (fopen_s(&fp, path, mode) != 0) return NULL;
    return fp;
}
#else
static FILE *t8_fopen(const char *path, const char *mode) { return fopen(path, mode); }
#endif

/* ---------------- 小工具 ---------------- */
static void scpy(char *dst, size_t cap, const char *src)
{
    size_t i;
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    for (i = 0; i + 1 < cap && src[i]; ++i) dst[i] = src[i];
    dst[i] = '\0';
}

/* 清洗：换行/控制字符/管道符（序列化分隔）→ 空格；保留 >=0x80 的 UTF-8 字节。 */
static void sanitize(char *dst, size_t cap, const char *src)
{
    size_t i, j = 0;
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    for (i = 0; src[i] && j + 1 < cap; ++i) {
        unsigned char c = (unsigned char)src[i];
        if (c == '\r' || c == '\n' || c == '\t' || c == '|' || c < 0x20)
            dst[j++] = ' ';
        else
            dst[j++] = (char)c;
    }
    dst[j] = '\0';
}

static void rtrim(char *s)
{
    size_t n = s ? strlen(s) : 0;
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\r' || s[n - 1] == '\n' ||
                 s[n - 1] == '\t')) s[--n] = '\0';
}

static bool ieq(const char *s, const char *lit)
{
    size_t i;
    if (!s || !lit) return false;
    for (i = 0; s[i] && lit[i]; ++i)
        if (tolower((unsigned char)s[i]) != tolower((unsigned char)lit[i])) return false;
    return s[i] == '\0' && lit[i] == '\0';
}

/* 大小写不敏感子串 */
static bool icontains(const char *hay, const char *needle)
{
    size_t i;
    if (!hay || !needle || !*needle) return false;
    for (i = 0; hay[i]; ++i) {
        size_t k = 0;
        while (needle[k] && hay[i + k] &&
               tolower((unsigned char)hay[i + k]) == tolower((unsigned char)needle[k])) ++k;
        if (!needle[k]) return true;
    }
    return false;
}

static void default_clock(char *buf, size_t cap, void *user)
{
    (void)user;
    scpy(buf, cap, "unknown");
}

/* ---------------- 状态字符串化 ---------------- */
const char *np_t8_status_name(np_t8_status_t s)
{
    switch (s) {
    case NP_T8_OK:           return "OK";
    case NP_T8_ERR_ARG:      return "ERR_ARG";
    case NP_T8_ERR_FULL:     return "ERR_FULL";
    case NP_T8_ERR_NOT_FOUND:return "ERR_NOT_FOUND";
    case NP_T8_ERR_DUP:      return "ERR_DUP";
    case NP_T8_ERR_DENIED:   return "ERR_DENIED";
    case NP_T8_ERR_STALE:    return "ERR_STALE";
    case NP_T8_ERR_IO:       return "ERR_IO";
    default:                 return "ERR_UNKNOWN";
    }
}

const char *np_t8_state_name(np_t8_state_t s)
{
    switch (s) {
    case NP_T8_ENABLED:     return "enabled";
    case NP_T8_DISABLED:    return "disabled";
    case NP_T8_ROLLED_BACK: return "rolled-back";
    default:                return "unknown";
    }
}

const char *np_t8_license_name(np_t8_license_t l)
{
    switch (l) {
    case NP_T8_LIC_OK:      return "ok";
    case NP_T8_LIC_REVIEW:  return "needs-review";
    case NP_T8_LIC_BLOCKED: return "blocked";
    case NP_T8_LIC_UNKNOWN: return "unknown";
    default:                return "unknown";
    }
}

/* ---------------- 许可合规判定 ---------------- */
np_t8_license_t np_t8_check_license(const char *license)
{
    if (!license || !*license) return NP_T8_LIC_UNKNOWN;
    /* 明确禁止优先 */
    if (icontains(license, "sspl") || icontains(license, "proprietary") ||
        icontains(license, "closed-source") || icontains(license, "non-commercial"))
        return NP_T8_LIC_BLOCKED;
    /* Copyleft：需人工审查 */
    if (icontains(license, "agpl") || icontains(license, "lgpl") ||
        icontains(license, "gpl") || icontains(license, "cc-by-sa"))
        return NP_T8_LIC_REVIEW;
    /* 宽松许可 */
    if (icontains(license, "mit") || icontains(license, "bsd") ||
        icontains(license, "apache") || icontains(license, "isc") ||
        icontains(license, "mpl") || icontains(license, "ofl") ||
        icontains(license, "zlib") || icontains(license, "unlicense") ||
        icontains(license, "cc0") || ieq(license, "public-domain"))
        return NP_T8_LIC_OK;
    return NP_T8_LIC_UNKNOWN;   /* 未知 → 默认需审查，不在自动安装白名单 */
}

/* ---------------- 审计环形缓冲 ---------------- */
static void audit_push(np_t8_ledger_t *l, const char *action, const char *tool,
                       const char *detail, np_t8_clock_fn clock, void *user)
{
    np_t8_audit_t *e;
    char ts[40] = "unknown";
    if (clock) clock(ts, sizeof ts, user);
    e = &l->audit[l->audit_head];
    scpy(e->action, sizeof e->action, action);
    scpy(e->tool, sizeof e->tool, tool);
    sanitize(e->detail, sizeof e->detail, detail ? detail : "");
    scpy(e->timestamp, sizeof e->timestamp, ts);
    l->audit_head = (l->audit_head + 1) % NP_T8_MAX_AUDIT;
    if (l->naudit < NP_T8_MAX_AUDIT) ++l->naudit;
}

int np_t8_audit_count(const np_t8_ledger_t *l)
{
    return l ? l->naudit : 0;
}

const np_t8_audit_t *np_t8_audit_at(const np_t8_ledger_t *l, int i)
{
    int start;
    if (!l || i < 0 || i >= l->naudit) return NULL;
    start = (l->audit_head - l->naudit + NP_T8_MAX_AUDIT) % NP_T8_MAX_AUDIT;
    return &l->audit[(start + i) % NP_T8_MAX_AUDIT];
}

/* ---------------- 账本查询 ---------------- */
void np_t8_init(np_t8_ledger_t *l, const char *source)
{
    if (!l) return;
    memset(l, 0, sizeof *l);
    scpy(l->source, sizeof l->source, source ? source : "local");
}

const np_t8_tool_t *np_t8_find(const np_t8_ledger_t *l, const char *tool_id)
{
    int i;
    if (!l || !tool_id || !*tool_id) return NULL;
    for (i = 0; i < l->n; ++i)
        if (strcmp(l->tools[i].id, tool_id) == 0) return &l->tools[i];
    return NULL;
}

static np_t8_tool_t *find_mut(np_t8_ledger_t *l, const char *tool_id)
{
    int i;
    for (i = 0; i < l->n; ++i)
        if (strcmp(l->tools[i].id, tool_id) == 0) return &l->tools[i];
    return NULL;
}

const char *np_t8_current_version(const np_t8_ledger_t *l, const char *tool_id)
{
    const np_t8_tool_t *t = np_t8_find(l, tool_id);
    if (!t || t->current < 0 || t->current >= t->n) return NULL;
    return t->versions[t->current].version;
}

/* ---------------- 版本记录 ---------------- */
np_t8_status_t np_t8_add_version(np_t8_ledger_t *l, const char *tool_id,
                                 const np_t8_version_t *v,
                                 np_t8_clock_fn clock, void *user)
{
    np_t8_tool_t *t;
    np_t8_license_t lic;
    int i, idx;
    char detail[NP_T8_MAX_TEXT];
    char ts[40] = "unknown";

    if (!l || !tool_id || !*tool_id || !v || !v->version[0])
        return NP_T8_ERR_ARG;
    lic = np_t8_check_license(v->license);
    if (lic == NP_T8_LIC_BLOCKED || lic == NP_T8_LIC_UNKNOWN)
        return NP_T8_ERR_DENIED;    /* fail-closed：未知/禁止许可不自动记录安装 */

    t = find_mut(l, tool_id);
    if (!t) {
        if (l->n >= NP_T8_MAX_TOOLS) return NP_T8_ERR_FULL;
        t = &l->tools[l->n++];
        memset(t, 0, sizeof *t);
        scpy(t->id, sizeof t->id, tool_id);
        t->current = -1;
        t->state = NP_T8_ENABLED;
    }
    for (i = 0; i < t->n; ++i)
        if (strcmp(t->versions[i].version, v->version) == 0)
            return NP_T8_ERR_DUP;
    if (t->n >= NP_T8_MAX_VERSIONS) return NP_T8_ERR_FULL;

    idx = t->n++;
    memcpy(&t->versions[idx], v, sizeof *v);
    /* 只保留审计元数据：清洗并强制许可等级/时间戳由本模块判定 */
    sanitize(t->versions[idx].source, sizeof t->versions[idx].source, v->source);
    sanitize(t->versions[idx].license, sizeof t->versions[idx].license, v->license);
    sanitize(t->versions[idx].install_cmd, sizeof t->versions[idx].install_cmd, v->install_cmd);
    t->versions[idx].license_level = lic;
    if (clock) clock(ts, sizeof ts, user);
    scpy(t->versions[idx].timestamp, sizeof t->versions[idx].timestamp, ts);
    t->current = idx;
    t->state = NP_T8_ENABLED;

    (void)snprintf(detail, sizeof detail, "安装版本 v%s · 许可 %s · 来源 %s",
                   t->versions[idx].version, np_t8_license_name(lic), t->versions[idx].source);
    audit_push(l, "install", tool_id, detail, clock, user);
    return NP_T8_OK;
}

/* ---------------- 一键停用 ---------------- */
np_t8_status_t np_t8_disable(np_t8_ledger_t *l, const char *tool_id,
                             np_t8_tool_fn disable_fn, void *user,
                             bool *external_applied)
{
    np_t8_tool_t *t;
    const char *ver;
    char detail[NP_T8_MAX_TEXT];
    if (external_applied) *external_applied = false;
    if (!l || !tool_id) return NP_T8_ERR_ARG;
    t = find_mut(l, tool_id);
    if (!t) return NP_T8_ERR_NOT_FOUND;
    if (t->state == NP_T8_DISABLED)
        return NP_T8_OK;    /* 幂等 */
    ver = (t->current >= 0 && t->current < t->n) ? t->versions[t->current].version : "";
    if (disable_fn && !disable_fn(t->id, ver, user))
        return NP_T8_ERR_IO;    /* 外部失败 → 账本不变 */
    t->state = NP_T8_DISABLED;
    if (external_applied && disable_fn) *external_applied = true;
    (void)snprintf(detail, sizeof detail, "停用工具（当前 v%s，未删文件）", ver);
    audit_push(l, "disable", tool_id, detail, NULL, user);
    return NP_T8_OK;
}

/* ---------------- 回滚候选计划 ---------------- */
np_t8_status_t np_t8_plan_rollback(const np_t8_ledger_t *l, const char *tool_id,
                                   np_t8_rollback_t *out)
{
    const np_t8_tool_t *t;
    if (!out) return NP_T8_ERR_ARG;
    memset(out, 0, sizeof *out);
    if (!l || !tool_id) return NP_T8_ERR_ARG;
    t = np_t8_find(l, tool_id);
    if (!t) return NP_T8_ERR_NOT_FOUND;

    scpy(out->tool, sizeof out->tool, t->id);
    scpy(out->provenance, sizeof out->provenance, l->source);
    out->candidate = true;
    out->from_index = t->current;

    if (t->current < 0 || t->current >= t->n) {
        scpy(out->reason, sizeof out->reason, "工具未启用任何版本，无可回滚目标");
        out->executable = false;
        return NP_T8_OK;
    }
    scpy(out->from_version, sizeof out->from_version, t->versions[t->current].version);
    if (t->current == 0) {
        (void)snprintf(out->reason, sizeof out->reason,
                       "v%s 是最早版本，无上一版本可回滚", out->from_version);
        out->executable = false;
        return NP_T8_OK;
    }
    scpy(out->to_version, sizeof out->to_version, t->versions[t->current - 1].version);
    out->executable = true;
    (void)snprintf(out->reason, sizeof out->reason,
                   "从 v%s 回滚到上一版本 v%s（来源：%s）",
                   out->from_version, out->to_version, l->source);
    out->nsteps = 3;
    scpy(out->steps[0], sizeof out->steps[0], "校验当前版本未变（乐观锁）");
    scpy(out->steps[1], sizeof out->steps[1], "经注入回调切换工具到上一版本");
    scpy(out->steps[2], sizeof out->steps[2], "提交账本回滚并追加审计（保留可追溯）");
    return NP_T8_OK;
}

/* ---------------- 回滚执行 ---------------- */
np_t8_status_t np_t8_apply_rollback(np_t8_ledger_t *l,
                                    const np_t8_rollback_t *plan,
                                    np_t8_tool_fn restore_fn, void *user,
                                    bool *external_applied)
{
    np_t8_tool_t *t;
    char detail[NP_T8_MAX_TEXT];
    if (external_applied) *external_applied = false;
    if (!l || !plan || !plan->executable || !plan->candidate)
        return NP_T8_ERR_ARG;
    t = find_mut(l, plan->tool);
    if (!t) return NP_T8_ERR_NOT_FOUND;
    /* 乐观锁：计划生成后账本版本链不得变化 */
    if (t->current != plan->from_index || t->current <= 0 ||
        t->current >= t->n || strcmp(t->versions[t->current].version,
                                      plan->from_version) != 0)
        return NP_T8_ERR_STALE;
    if (t->current - 1 >= t->n || strcmp(t->versions[t->current - 1].version,
                                          plan->to_version) != 0)
        return NP_T8_ERR_STALE;
    if (restore_fn && !restore_fn(t->id, plan->to_version, user))
        return NP_T8_ERR_IO;    /* 外部失败 → 账本不变 */
    t->current -= 1;
    t->state = NP_T8_ROLLED_BACK;
    if (external_applied && restore_fn) *external_applied = true;
    (void)snprintf(detail, sizeof detail, "回滚 v%s → v%s（候选计划·保留审计）",
                   plan->from_version, plan->to_version);
    audit_push(l, "rollback", t->id, detail, NULL, user);
    return NP_T8_OK;
}

/* ---------------- 持久化 ----------------
 * 格式（每行 key=value；复合字段用 '|' 分隔，install_cmd/detail 放最后吃剩余）：
 *   source=...
 *   ntools=N
 *   tool=<id>|<n>|<current>|<state>
 *   ver=<tool>|<version>|<source>|<sha256>|<license>|<timestamp>|<level>|<cand>|<install_cmd>
 *   naudit=N
 *   audit=<action>|<tool>|<timestamp>|<detail>
 */
static void write_kv(FILE *fp, const char *key, const char *val)
{
    (void)fprintf(fp, "%s=%s\n", key, val ? val : "");
}

np_t8_status_t np_t8_save(const np_t8_ledger_t *l, const char *path)
{
    FILE *fp;
    int i, j;
    char buf[4 * NP_T8_MAX_REF], line[NP_T8_MAX_CMD + 64];

    if (!l || !path || !*path) return NP_T8_ERR_ARG;
    fp = t8_fopen(path, "wb");
    if (!fp) return NP_T8_ERR_IO;

    write_kv(fp, "source", l->source);
    (void)fprintf(fp, "ntools=%d\n", l->n);
    for (i = 0; i < l->n; ++i) {
        const np_t8_tool_t *t = &l->tools[i];
        (void)snprintf(line, sizeof line, "%s|%d|%d|%d", t->id, t->n, t->current,
                       (int)t->state);
        write_kv(fp, "tool", line);
        for (j = 0; j < t->n; ++j) {
            const np_t8_version_t *v = &t->versions[j];
            (void)snprintf(buf, sizeof buf, "%s|%s|%s|%s|%s|%s|%d|%d|%s",
                           t->id, v->version, v->source, v->sha256, v->license,
                           v->timestamp, (int)v->license_level, v->candidate ? 1 : 0,
                           v->install_cmd);
            write_kv(fp, "ver", buf);
        }
    }
    (void)fprintf(fp, "naudit=%d\n", l->naudit);
    for (i = 0; i < l->naudit; ++i) {
        const np_t8_audit_t *au = np_t8_audit_at(l, i);
        if (!au) continue;
        (void)snprintf(buf, sizeof buf, "%s|%s|%s|%s", au->action, au->tool,
                       au->timestamp, au->detail);
        write_kv(fp, "audit", buf);
    }
    (void)fclose(fp);
    return NP_T8_OK;
}

/* 取 line 中第 idx 个 '|' 段到 out（从 1 开始）；返回下一段起点或 NULL。
 * last=true 时把剩余全部（含 '|'）作为该段。 */
static const char *next_field(const char *p, char *out, size_t cap, bool last)
{
    const char *bar;
    if (!p) { out[0] = '\0'; return NULL; }
    if (last) { scpy(out, cap, p); return NULL; }
    bar = strchr(p, '|');
    if (!bar) { scpy(out, cap, p); return NULL; }
    if ((size_t)(bar - p) >= cap) {
        memcpy(out, p, cap - 1); out[cap - 1] = '\0';
    } else {
        memcpy(out, p, (size_t)(bar - p)); out[bar - p] = '\0';
    }
    return bar + 1;
}

np_t8_status_t np_t8_load(np_t8_ledger_t *l, const char *path)
{
    FILE *fp;
    char line[4 * NP_T8_MAX_REF];
    np_t8_ledger_t tmp;
    int expect_n[NP_T8_MAX_TOOLS];
    int i, ntools = 0, naudit = 0;

    if (!l || !path || !*path) return NP_T8_ERR_ARG;
    fp = t8_fopen(path, "rb");
    if (!fp) return NP_T8_ERR_IO;
    memset(&tmp, 0, sizeof tmp);
    memset(expect_n, 0, sizeof expect_n);
    scpy(tmp.source, sizeof tmp.source, "local");

    while (fgets(line, sizeof line, fp)) {
        char *val, *eq;
        rtrim(line);
        eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        val = eq + 1;
        if (strcmp(line, "source") == 0) {
            scpy(tmp.source, sizeof tmp.source, val);
        } else if (strcmp(line, "ntools") == 0) {
            ntools = atoi(val);
            if (ntools < 0 || ntools > NP_T8_MAX_TOOLS) { (void)fclose(fp); return NP_T8_ERR_IO; }
        } else if (strcmp(line, "tool") == 0) {
            char id[NP_T8_MAX_ID], sn[32], sc[32], ss[32];
            const char *p = val;
            p = next_field(p, id, sizeof id, false);
            p = next_field(p, sn, sizeof sn, false);
            p = next_field(p, sc, sizeof sc, false);
            (void)next_field(p, ss, sizeof ss, true);
            if (!id[0] || !sn[0] || !sc[0] || tmp.n >= NP_T8_MAX_TOOLS) {
                (void)fclose(fp); return NP_T8_ERR_IO;
            }
            {
                np_t8_tool_t *t = &tmp.tools[tmp.n++];
                int want_n = atoi(sn);
                memset(t, 0, sizeof *t);
                scpy(t->id, sizeof t->id, id);
                /* 注意：t->n 由后续 ver 行逐条累加，这里只记期望值用于校验。 */
                expect_n[tmp.n - 1] = want_n;
                t->current = atoi(sc);
                t->state = (np_t8_state_t)atoi(ss);
                if (want_n < 0 || want_n > NP_T8_MAX_VERSIONS ||
                    t->current < -1 || t->current >= want_n) {
                    (void)fclose(fp); return NP_T8_ERR_IO;
                }
            }
        } else if (strcmp(line, "ver") == 0) {
            char tid[NP_T8_MAX_ID], ver[NP_T8_MAX_VER], src[NP_T8_MAX_REF];
            char sha[65], lic[NP_T8_MAX_TEXT], ts[40], sl[32], sc[32], cmd[NP_T8_MAX_CMD];
            const char *p = val;
            np_t8_tool_t *t = NULL;
            p = next_field(p, tid, sizeof tid, false);
            p = next_field(p, ver, sizeof ver, false);
            p = next_field(p, src, sizeof src, false);
            p = next_field(p, sha, sizeof sha, false);
            p = next_field(p, lic, sizeof lic, false);
            p = next_field(p, ts, sizeof ts, false);
            p = next_field(p, sl, sizeof sl, false);
            p = next_field(p, sc, sizeof sc, false);
            (void)next_field(p, cmd, sizeof cmd, true);
            for (i = 0; i < tmp.n; ++i)
                if (strcmp(tmp.tools[i].id, tid) == 0) { t = &tmp.tools[i]; break; }
            if (!t || !ver[0] || t->n >= NP_T8_MAX_VERSIONS) {
                (void)fclose(fp); return NP_T8_ERR_IO;
            }
            {
                np_t8_version_t *v = &t->versions[t->n++];
                memset(v, 0, sizeof *v);
                scpy(v->version, sizeof v->version, ver);
                scpy(v->source, sizeof v->source, src);
                scpy(v->sha256, sizeof v->sha256, sha);
                scpy(v->license, sizeof v->license, lic);
                scpy(v->install_cmd, sizeof v->install_cmd, cmd);
                scpy(v->timestamp, sizeof v->timestamp, ts);
                v->license_level = (np_t8_license_t)atoi(sl);
                v->candidate = atoi(sc) != 0;
            }
        } else if (strcmp(line, "naudit") == 0) {
            naudit = atoi(val);
            if (naudit < 0 || naudit > NP_T8_MAX_AUDIT) { (void)fclose(fp); return NP_T8_ERR_IO; }
        } else if (strcmp(line, "audit") == 0) {
            char act[32], tool[NP_T8_MAX_ID], ts[40], detail[NP_T8_MAX_TEXT];
            const char *p = val;
            np_t8_audit_t *au;
            p = next_field(p, act, sizeof act, false);
            p = next_field(p, tool, sizeof tool, false);
            p = next_field(p, ts, sizeof ts, false);
            (void)next_field(p, detail, sizeof detail, true);
            if (tmp.naudit >= NP_T8_MAX_AUDIT) { (void)fclose(fp); return NP_T8_ERR_IO; }
            au = &tmp.audit[tmp.naudit++];
            memset(au, 0, sizeof *au);
            scpy(au->action, sizeof au->action, act);
            scpy(au->tool, sizeof au->tool, tool);
            scpy(au->timestamp, sizeof au->timestamp, ts);
            scpy(au->detail, sizeof au->detail, detail);
        }
    }
    (void)fclose(fp);
    if (tmp.n != ntools || tmp.naudit != naudit) return NP_T8_ERR_IO;
    /* 校验每个工具实际读到的版本数与 tool 行声明一致（坏文件 fail-closed）。 */
    for (i = 0; i < tmp.n; ++i)
        if (tmp.tools[i].n != expect_n[i]) return NP_T8_ERR_IO;
    /* 环形缓冲：加载的 audit[0..n-1] 为最旧→最新，head 指向下一位 */
    tmp.audit_head = tmp.naudit % NP_T8_MAX_AUDIT;
    memcpy(l, &tmp, sizeof tmp);   /* fail-closed：全部解析成功才整体提交 */
    return NP_T8_OK;
}

/* ---------------- Markdown 报告 ---------------- */
int np_t8_render(const np_t8_ledger_t *l, char *out, size_t cap)
{
    int used = 0, i, j;
    char tmp[NP_T8_MAX_RENDER];
    if (!out || cap == 0) return 0;
    out[0] = '\0';
    if (!l) return 0;
/* snprintf is called through a helper so APPEND() with no variadic args
 * stays valid C99: GCC/Clang reject an empty __VA_ARGS__ in strict mode. */
#define APPEND(...) do { \
    (void)snprintf(tmp, sizeof tmp, __VA_ARGS__); \
    if ((size_t)used + strlen(tmp) + 1 < cap) { \
        memcpy(out + used, tmp, strlen(tmp)); used += (int)strlen(tmp); out[used] = '\0'; \
    } \
} while (0)

    APPEND("# T8 审计 · 许可 · 回滚报告\n\n- 账本来源：%s\n- 工具数：%d\n\n",
           l->source, l->n);
    for (i = 0; i < l->n; ++i) {
        const np_t8_tool_t *t = &l->tools[i];
        APPEND("## %s（%s）\n", t->id, np_t8_state_name(t->state));
        for (j = 0; j < t->n; ++j) {
            const np_t8_version_t *v = &t->versions[j];
            APPEND("- v%s [%s]%s：许可 %s / %s；SHA-256 %s；源 %s；命令 %s；%s\n",
                   v->version, np_t8_license_name(v->license_level),
                   (j == t->current) ? " ← 当前" : "",
                   v->license[0] ? v->license : "(空)",
                   v->candidate ? "AI/外部声明" : "白名单核实",
                   v->sha256[0] ? v->sha256 : "(未提供)",
                   v->source[0] ? v->source : "(未知)",
                   v->install_cmd[0] ? v->install_cmd : "(未记录)",
                   v->timestamp[0] ? v->timestamp : "unknown");
        }
        APPEND("\n");
    }
    APPEND("## 审计（最近 %d 条）\n\n", l->naudit);
    for (i = 0; i < l->naudit; ++i) {
        const np_t8_audit_t *au = np_t8_audit_at(l, i);
        if (au) APPEND("- [%s] %s / %s：%s\n", au->timestamp, au->action, au->tool, au->detail);
    }
    APPEND("\n---\n诚实边界：本账本只记录本地元数据（源/哈希/版本/命令/许可证），"
           "不上传二进制、不含明文密钥；停用与回滚的实际生效由调用方注入回调完成，"
           "本模块仅出具候选计划与审计留痕。\n");
#undef APPEND
    return used;
}
