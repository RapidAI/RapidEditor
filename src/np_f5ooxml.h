#ifndef NP_F5OOXML_H
#define NP_F5OOXML_H

/*
 * np_f5ooxml.h — F2 → F5 证据回跳联调（只读）。
 *
 * F2 (np_ooxml) 从 OPC 包得到结构节点与 /part#/tag[i] 路径、part_offset；
 * F5 (np_f5path) 能在调用方提供的文本里把同一路径解析成字节区间并回读。
 * 本模块把两者接起来：解包后的 XML 部件只进入内存缓冲，不写盘。
 * XML 路径：先用 F2 节点路径做白名单，F5 区间起点必须与 F2 part_offset 一致。
 * sheet!cell / table.col.row：先用 workbook.xml 的 sheet 节点做 F2 锚点，
 * 再由 rels 找到工作表 XML，定位真实 <c r="..."> 元素的字节区间。
 * 最后绑定 B5 Citation 并本地回读 CRC32；任何一步不一致都 fail-closed。
 *
 * 纯 C99、UI-free、无网络、无 spawn。
 */
#ifdef __cplusplus
extern "C" {
#endif

#include "np_ooxml.h"
#include "np_f5path.h"
#include "np_citation.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    NP_F5OX_OK = 0,
    NP_F5OX_ERR_ARG,
    NP_F5OX_ERR_OPEN,
    NP_F5OX_ERR_TOO_BIG,
    NP_F5OX_ERR_CRC,        /* 调用方给的期望 CRC 与磁盘文件不一致 */
    NP_F5OX_ERR_PARSE,
    NP_F5OX_ERR_NO_NODE,    /* XML 路径未命中 F2 真实节点 */
    NP_F5OX_ERR_NO_SHEET,   /* 工作表名/序号不存在 */
    NP_F5OX_ERR_NO_CELL,    /* 工作表 XML 里找不到该单元格 */
    NP_F5OX_ERR_ANCHOR,     /* workbook sheet 节点与 F2 结构树冲突 */
    NP_F5OX_ERR_NO_PART,
    NP_F5OX_ERR_EXTRACT,
    NP_F5OX_ERR_LOCATE,
    NP_F5OX_ERR_DRIFT,      /* F5 定位与 F2 part_offset 冲突 */
    NP_F5OX_ERR_READBACK,
    NP_F5OX_ERR_CITE
} np_f5ox_status_t;

const char *np_f5ox_status_name(np_f5ox_status_t s);

typedef struct {
    np_f5ox_status_t  status;
    char              part[NP_OX_MAX_PATH];       /* 命中的 OPC 部件名 */
    char              path[NP_F5_PATH_CAP];       /* F5 规范化结构路径 */
    char              label[NP_OX_MAX_LABEL];     /* F2 节点标签 */
    np_ox_node_type_t node_type;
    /* XML 路径：f2_offset = 命中节点在 part 内的偏移，且 == range.start。
     * sheet/table 路径：part 是工作表 XML，f2_offset 是 workbook.xml 里
     * 对应 <sheet> 节点的偏移（F2 锚点），range.start 是工作表内 <c> 偏移。 */
    char              anchor_part[NP_OX_MAX_PATH];
    uint64_t          f2_offset;
    uint64_t          anchor_offset;
    np_f5_range_t     range;                      /* 定位的 [start,end) */
    char              excerpt[NP_F5_EXCERPT_CAP]; /* 本地回读片段 */
    uint32_t          hash;                       /* 回读片段 CRC32 */
    np_citation_t     citation;                   /* 已绑定范围+哈希的 B5 引用 */
} np_f5ox_result_t;

/* 从磁盘 OOXML 包校验一条 F5 结构路径。expected_crc 为 0 时不校验文件内容；
 * UI 应传入绑定时的 CRC，避免「编辑器里没保存」造成的假匹配。 */
bool np_f5ox_verify_file(const char *docx_path, const char *f5_path,
                         uint32_t expected_crc, np_f5ox_result_t *out);

/* 从内存 zip 字节校验（调用方保留 zip 所有权）。 */
bool np_f5ox_verify_mem(const unsigned char *zip, size_t zip_len,
                        const char *f5_path, np_f5ox_result_t *out);

#ifdef __cplusplus
}
#endif
#endif /* NP_F5OOXML_H */
