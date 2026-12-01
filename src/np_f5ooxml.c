/* np_f5ooxml.c — F2 → F5 证据回跳联调（只读、fail-closed）。
 *
 * 关键不变量：
 *   1. 结构路径必须先命中 np_ooxml 真实解析出的节点（不信任模型路径）；
 *   2. XML 部件只解包到内存缓冲，不写盘；
 *   3. F5 定位的起点必须与 F2 part_offset 完全一致，否则判为漂移并拒绝；
 *   4. Citation 绑定范围与本地回读 CRC32 后再输出，失败不动 out。
 */
#include "np_f5ooxml.h"
#include "np_integrity.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
/* MSVC /W4 下 fopen 触发 C4996，统一走 fopen_s。 */
static FILE *fx_fopen(const char *path, const char *mode) {
    FILE *fp = NULL;
    if (fopen_s(&fp, path, mode) != 0) return NULL;
    return fp;
}
#else
static FILE *fx_fopen(const char *path, const char *mode) {
    return fopen(path, mode);
}
#endif

const char *np_f5ox_status_name(np_f5ox_status_t s) {
    switch (s) {
        case NP_F5OX_OK:          return "OK";
        case NP_F5OX_ERR_ARG:     return "参数无效";
        case NP_F5OX_ERR_OPEN:    return "无法读取文档";
        case NP_F5OX_ERR_TOO_BIG: return "文档或部件超限";
        case NP_F5OX_ERR_CRC:     return "文档已变更";
        case NP_F5OX_ERR_PARSE:   return "OOXML 解析失败";
        case NP_F5OX_ERR_NO_NODE: return "路径未命中结构节点";
        case NP_F5OX_ERR_NO_PART: return "部件不存在";
        case NP_F5OX_ERR_EXTRACT: return "部件解包失败";
        case NP_F5OX_ERR_LOCATE:  return "F5 定位失败";
        case NP_F5OX_ERR_DRIFT:   return "F2/F5 偏移漂移";
        case NP_F5OX_ERR_READBACK:return "本地回读失败";
        case NP_F5OX_ERR_CITE:    return "引用校验失败";
        default:                  return "?";
    }
}

static void fx_fail(np_f5ox_result_t *out, np_f5ox_status_t st) {
    if (out) out->status = st;
}

/* p.part 的静态快照：core 内调用点需要稳定指针。 */
static const char *part_of(const np_f5_path_t *p);

/* OPC 部件名在 F2 节点路径里带前导 '/'，输入语法允许省略；统一去掉后比较。 */
static bool fx_canonical(const np_f5_path_t *src, char *buf, size_t cap) {
    np_f5_path_t p = *src;
    const char *s = p.part;
    while (*s == '/') s++;
    snprintf(p.part, sizeof p.part, "%s", s);
    return np_f5_format(&p, buf, cap);
}

/* 把 F2 节点路径与输入路径都规范化后比较；节点路径本身即白名单。 */
static bool fx_node_matches(const np_ox_node_t *nd, const char *canon) {
    np_f5_path_t p;
    char buf[NP_F5_PATH_CAP];
    if (!nd || !canon || nd->type == NP_OX_NODE_PART) return false;
    if (!np_f5_parse(nd->path, &p)) return false;   /* 部件根节点无 # */
    if (!fx_canonical(&p, buf, sizeof buf)) return false;
    return strcmp(buf, canon) == 0;
}

static bool fx_verify_core(const unsigned char *zip, size_t zip_len,
                           const char *file_hint, const char *f5_path,
                           np_f5ox_result_t *out) {
    np_f5_path_t p;
    char canon[NP_F5_PATH_CAP];
    np_ox_doc_t *doc = NULL;
    char *text = NULL;
    bool ok = false;
    size_t text_len = 0;
    int node = -1;

    if (!out) return false;
    memset(out, 0, sizeof *out);
    out->status = NP_F5OX_ERR_ARG;
    if (!zip || !zip_len || !f5_path || !*f5_path) return false;
    if (!np_f5_parse(f5_path, &p)) { fx_fail(out, NP_F5OX_ERR_ARG); return false; }
    if (!fx_canonical(&p, canon, sizeof canon)) {
        fx_fail(out, NP_F5OX_ERR_ARG);
        return false;
    }

    doc = (np_ox_doc_t *)malloc(sizeof *doc);
    text = (char *)malloc((size_t)NP_OX_MAX_XML + 1u);
    if (!doc || !text) { fx_fail(out, NP_F5OX_ERR_TOO_BIG); goto done; }

    if (np_ox_parse_mem(zip, zip_len, doc) != NP_OX_OK || !doc->valid) {
        fx_fail(out, NP_F5OX_ERR_PARSE);
        goto done;
    }
    for (int i = 0; i < doc->nnodes; i++) {
        if (fx_node_matches(&doc->nodes[i], canon)) { node = i; break; }
    }
    if (node < 0) { fx_fail(out, NP_F5OX_ERR_NO_NODE); goto done; }

    {
        const char *part = p.part;
        while (*part == '/') part++;              /* OPC 部件表不带前导斜杠 */
        if (!*part) { fx_fail(out, NP_F5OX_ERR_NO_PART); goto done; }
        np_ox_status_t xs = np_ox_extract_part_mem(zip, zip_len, doc, part,
                                 (unsigned char *)text,
                                 (size_t)NP_OX_MAX_XML + 1u, &text_len);
        if (xs != NP_OX_OK) {
            fx_fail(out, xs == NP_OX_ERR_TOO_BIG ? NP_F5OX_ERR_TOO_BIG :
                    xs == NP_OX_ERR_NOT_OPC ? NP_F5OX_ERR_NO_PART :
                    NP_F5OX_ERR_EXTRACT);
            goto done;
        }
    }

    {
        np_f5_range_t r;
        np_citation_t cite;
        uint32_t h = 0;
        const np_ox_node_t *nd = &doc->nodes[node];
        if (!np_f5_locate(&p, text, text_len, &r)) {
            fx_fail(out, NP_F5OX_ERR_LOCATE);
            goto done;
        }
        /* F2 与 F5 必须指向同一处字节；不一致说明某一侧索引语义漂移。 */
        if (r.start != nd->part_offset) {
            fx_fail(out, NP_F5OX_ERR_DRIFT);
            goto done;
        }
        if (!np_f5_make_citation(file_hint ? file_hint : "memory.ooxml",
                                 canon, &cite)) {
            fx_fail(out, NP_F5OX_ERR_CITE);
            goto done;
        }
        cite.start = r.start;
        cite.end = r.end;
        {
            np_f5_range_t r2;
            char ex[NP_F5_EXCERPT_CAP];
            if (!np_f5_verify(&cite, text, text_len, &r2, ex, sizeof ex, &h)) {
                fx_fail(out, NP_F5OX_ERR_CITE);
                goto done;
            }
            (void)r2;
            out->hash = h;
            memcpy(out->excerpt, ex, sizeof ex);
        }
        cite.excerpt_hash = h;

        out->status = NP_F5OX_OK;
        out->node_type = nd->type;
        out->f2_offset = nd->part_offset;
        out->range = r;
        out->citation = cite;
        snprintf(out->part, sizeof out->part, "%s", part_of(&p));
        snprintf(out->path, sizeof out->path, "%s", canon);
        snprintf(out->label, sizeof out->label, "%s", nd->label);
        ok = true;
    }

done:
    free(text);
    free(doc);
    return ok;
}

/* p.part 的静态快照：core 内调用点需要稳定指针。 */
static const char *part_of(const np_f5_path_t *p) {
    const char *s = p->part;
    while (*s == '/') s++;
    return s;
}

bool np_f5ox_verify_mem(const unsigned char *zip, size_t zip_len,
                        const char *f5_path, np_f5ox_result_t *out) {
    return fx_verify_core(zip, zip_len, NULL, f5_path, out);
}

bool np_f5ox_verify_file(const char *docx_path, const char *f5_path,
                         uint32_t expected_crc, np_f5ox_result_t *out) {
    if (!out) return false;
    memset(out, 0, sizeof *out);
    out->status = NP_F5OX_ERR_ARG;
    if (!docx_path || !*docx_path || !f5_path) return false;

    FILE *f = fx_fopen(docx_path, "rb");
    if (!f) { fx_fail(out, NP_F5OX_ERR_OPEN); return false; }
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); fx_fail(out, NP_F5OX_ERR_OPEN); return false; }
    long szl = ftell(f);
    if (szl < 0 || (uint64_t)szl > NP_OX_MAX_ZIP) {
        fclose(f); fx_fail(out, NP_F5OX_ERR_TOO_BIG); return false;
    }
    rewind(f);
    size_t n = (size_t)szl;
    unsigned char *buf = (unsigned char *)malloc(n ? n : 1);
    if (!buf) { fclose(f); fx_fail(out, NP_F5OX_ERR_TOO_BIG); return false; }
    if (n && fread(buf, 1, n, f) != n) {
        free(buf); fclose(f); fx_fail(out, NP_F5OX_ERR_OPEN); return false;
    }
    fclose(f);

    if (expected_crc && np_crc32(buf, n) != expected_crc) {
        free(buf); fx_fail(out, NP_F5OX_ERR_CRC); return false;
    }
    {
        const char *base = docx_path;
        const char *q;
        for (q = docx_path; *q; q++)
            if (*q == '/' || *q == '\\') base = q + 1;
        bool ok = fx_verify_core(buf, n, base, f5_path, out);
        free(buf);
        return ok;
    }
}
