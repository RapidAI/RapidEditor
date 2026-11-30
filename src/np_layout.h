/* np_layout.h — D4: 自适应布局数据层（蓝图 S3 探索池 · P2 · L 规模）。
 *
 * 蓝图 D1–D4 探索池出口原则：「只在真实样本验证后转正」。本轮只做
 * **可单测的决策数据层**：视口宽度 → 断点 → 面板预算裁决 → 比例钳制 →
 * 决策摘要。不做窗口驱动、不自动改用户面板开关、不改 vendor/CUI。
 *
 * 与既有设施的关系（核实过、不重复造轮子）：
 *   - vendor/CUI 有 cui_split / cui_box.min_width / CUI_PCT，自带 min 钳制
 *     与 0.02..0.98 布局 clamp，但**没有断点/优先级裁决 API**；
 *   - vendor/CUI 有 cui_viewport_size()，但 src/ 从未调用；
 *   - rapideditor.c 的 dock 是 14 路互斥 if/else 链（show_ai 优先级最高），
 *     本模块的面板优先级与之**逐项对齐**，裁决结果只作建议。
 *
 * 边界与红线：
 *   - UI-free 纯 C99，无窗口/SImGUI 依赖；不联网、不 spawn、不写文件；
 *   - fail-closed：非法视口/非法阈值/未知面板位 → 整体拒绝（不输出半截规划）；
 *   - 预算不足时只保留优先级最高且放得下的那一个 dock（与互斥链一致），
 *     一个都放不下 → 可见面板 0，只留工作区；
 *   - ratio 钳制与 cui_split 的三道机制对齐（min1+min2 超界、拖拽边界、
 *     0.02..0.98 clamp），但本模块只算不改调用方状态。
 */
#ifndef NP_LAYOUT_H
#define NP_LAYOUT_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------- 断点 -- */
enum {
    NP_LAY_BP_COMPACT = 1,      /* 窄屏：只允许前 2 高优面板 */
    NP_LAY_BP_MEDIUM  = 2,      /* 中屏：前 6 */
    NP_LAY_BP_WIDE    = 3       /* 宽屏：全部 14 */
};

/* 面板位（bit 0 优先级最高，与 rapideditor.c dock 链顺序一致）。 */
enum {
    NP_LAY_P_AI       = 1u << 0,
    NP_LAY_P_WORKBENCH= 1u << 1,
    NP_LAY_P_PLAN     = 1u << 2,
    NP_LAY_P_OOXML    = 1u << 3,
    NP_LAY_P_REVIEW   = 1u << 4,
    NP_LAY_P_B4       = 1u << 5,
    NP_LAY_P_AGENT    = 1u << 6,
    NP_LAY_P_T8       = 1u << 7,
    NP_LAY_P_C1       = 1u << 8,
    NP_LAY_P_C4       = 1u << 9,
    NP_LAY_P_RAG      = 1u << 10,
    NP_LAY_P_COLLAB   = 1u << 11,
    NP_LAY_P_MM       = 1u << 12,
    NP_LAY_P_SIDEBAR  = 1u << 13
};
#define NP_LAY_PANEL_COUNT 14
#define NP_LAY_PANEL_ALL   ((1u << NP_LAY_PANEL_COUNT) - 1u)

/* 主工作区永远保留的最小宽度（低于此值不再分配 dock）。 */
#define NP_LAY_MAIN_MIN      400
#define NP_LAY_CFG_SAVE_CAP  128
#define NP_LAY_PLAN_CAP      512

typedef struct {
    int  compact_th;            /* < compact_th → COMPACT（默认 900） */
    int  medium_th;             /* < medium_th → MEDIUM，否则 WIDE（默认 1400） */
    int  sidebar_reserve;       /* 侧栏占位宽（默认 175） */
    int  dock_reserve;          /* dock 最小可用宽（默认 260） */
    int  auto_apply;            /* 0/1：仅供 UI 展示建议，模块不执行 */
} np_layout_cfg_t;

typedef struct {
    int  bp;                    /* NP_LAY_BP_* */
    int  view_w;                /* 视口宽（原样记录） */
    int  budget;                /* dock 可用预算（视口 - 主区 - 侧栏占位） */
    unsigned visible;           /* 裁决后应显示的面板位（0/1 位，互斥链限定单个） */
    unsigned folded;            /* active 中被折叠的面板位 */
    int  rank;                  /* 可见面板在激活集中的优先级序号（0-based，-1 无） */
    int  rank_cap;              /* 当前断点允许的面板数上限 */
    float ratio;                /* 钳制后的 split 比例（无面板 = 1.0） */
} np_layout_plan_t;

/* 默认配置（900 / 1400 / 175 / 260 / auto=0）。 */
void np_layout_cfg_init(np_layout_cfg_t *cfg);

/* 策划：给定视口宽与激活面板位掩码，产出规划。
 * 拒绝条件：width<=0 / 阈值非法 / 未知面板位。active=0 是合法「仅工作区」。 */
bool np_layout_plan(const np_layout_cfg_t *cfg, int view_w,
                    unsigned active, np_layout_plan_t *out);

/* 与 cui_split 对齐的比例钳制：min1+min2 超界→0.5；否则 clamp 到
 * [min1/avail, 1-min2/avail] 再 clamp 到 [0.02,0.98]；NaN/非法→0.5。 */
float np_layout_clamp_ratio(float ratio, float min1, float min2, float avail);

/* 面板位 → 名字（未知位返回 "?"）。 */
const char *np_layout_panel_name(unsigned bit);

/* 决策摘要文本（候选、供人读）：断点/预算/可见/折叠数/ratio。
 * 缓冲不足整条拒绝，不输出半截文本。 */
bool np_layout_plan_render(const np_layout_plan_t *p, char *out, size_t cap);

/* ---------------- 单行配置 / 持久化（config.ini d4ly 键） ----------------
 * 格式 5 段：compact|medium|sidebar|dock|auto
 * 段数≠5、空段、非数字、阈值非递增、越界 → 整体拒绝。 */
bool np_layout_cfg_save(const np_layout_cfg_t *cfg, char *out, size_t cap);
bool np_layout_cfg_load(np_layout_cfg_t *cfg, const char *s);

#ifdef __cplusplus
}
#endif
#endif /* NP_LAYOUT_H */
