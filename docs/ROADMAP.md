# 改进路线图：收敛 AI 原生架构

> 2026-12-05 制定，2026-12-05 复核修订。基于对 HEAD `70863a8`（v1.3.16）的全量代码 review。
> 起因：功能面已经很宽，但 AI 闭环很浅——存在四组双实现，主干与 S0 底座脱节，
> 真正调用模型的代码只有 5 处，大量模块的"AI 能力"是剪贴板人工中转。
>
> **每批的红线不变**：完整六步预检全绿（`scripts/preflight_release.ps1`），
> 129 单测 + E2E 不回归。任何一批做不到这一点就不要合并。

---

## 方案复核（2026-12-05）

初版路线图写完后逐条对照源码复核，发现 **1 处阻断性缺陷**和 6 处需要修正的设计缺口。
本节记录复核结论，修订已并入下方各批次。

### 阻断：批次 3 依赖一个仓库里不存在的东西

**仓库没有 JSON 解析器。** `np_openai.c:9` 的 `np_openai_json_get_string` 是
`strstr(json, "\"key\"")` 找**第一个**匹配，再手工反转义（含 surrogate pair 处理）。
全仓共三套各自为政的 JSON 提取：

| 模块 | 实现 |
|---|---|
| `np_openai.c` | `np_openai_json_get_string`（strstr + 手工 unescape） |
| `np_mcp.h` | `np_mcp_json_string` / `json_member_string` / `json_array_len` / `json_array_elem` / `json_escape` |
| `np_maclaw.c` | 自带请求体构造与响应提取 |

`tool_calls` 的结构恰好是 strstr 方案**无法处理**的三种形态：

1. **对象数组**——一次响应可能有多个 tool_call，strstr 只能拿到第一个。
2. **嵌套同名键**——`function.name` 与顶层 `name` 会同时命中 `"name"`。
3. **内嵌转义 JSON**——`arguments` 是一个字符串，值本身是转义后的 JSON。

所以**批次 3 在补上 JSON 读取层之前无法开工**。初版把批次 3 的风险写成
"涉及 SSE 流式解析与多轮状态"，漏掉了这个真正的前置条件。已新增**批次 0**。

### 顺带发现一个现存缺陷（非本次引入）

`np_openai.c:215` 的非流式路径用 `strstr` 取整个响应里**第一个** `"content"`。
当模型返回的 content 本身含 `"content"` 字样时（用户在编辑器里讨论 JSON、
或让模型输出 JSON 文档），会取到错误位置。流式路径逐行解析，同样受影响。
批次 0 的解析器会一并修掉。

### 其余 6 处修正

| # | 初版的问题 | 修正 |
|---|---|---|
| A | 批次 3 建议"先在非流式路径打通，流式作为后续增量" | 主面板走的就是流式（`rapideditor.c:5981`），非流式只是 fallback。已把批次 3 拆成 3a/3b，并写明两种取舍的代价 |
| B | 批次 4 要求 provenance 填 model | `np_provenance_t` 没有 model 字段（只有 `tool`/`source`/`sha256`/`revision`）。已补决策点 |
| C | 批次 4 未提 `np_job_create` 的 track/kind 映射 | `np_job_kind_t` 7 种全是"产出补丁/分析/搜索/安装/反编译"，**没有"纯生成/问答"**。AI 面板的润色/翻译/解释无处可归。已补设计缺口 |
| D | 批次 3 未定义"工具执行"接口 | `np_registry_route` 只返回 id 字符串数组，不含执行入口。批次 6/7 接进来的 MCP/Skill 工具将没有统一调用面。已补为批次 3a 的交付物 |
| E | 批次 6 只说"标记 NP_RISK_* / NP_SCOPE_*" | 没说**怎么从 MCP 工具推导**风险与权限——这是安全关键。已补 fail-closed 推导规则 |
| F | 批次 1 提到 `np_ignore_check` 有 `is_dir` 参数但未给方案 | `np_ignore_matches(ig, path)` 只有 path。统一后 `dir/` 目录语义在 `np_ctx_build` 路径上仍会失效。已补解决方案 |

另修正：初版称 `np_job` 有"29 个 API"，实际导出 23 个。

### 补充的两条通用要求

- **批次 4/5 必须带运行时开关**。这两批触及用户最常用的 AI 面板主路径，
  出问题最难定位。config 键一键退回旧路径，不能只靠"单独 commit"。
- **每批要有运行期可观测证据**。不只是测试全绿——面板或日志里要能看到
  "改造确实生效"的痕迹。否则会重演 v1.3.14：CI 全绿，而功能实际失效。

---

## 问题总览

| # | 问题 | 位置 | 性质 |
|---|---|---|---|
| 0 | 无 JSON 解析器，三套重复的 strstr 提取 | `np_openai.c:9` / `np_mcp.h` / `np_maclaw.c` | **批次 3 阻断项** |
| 1 | `.aiignore` 在 Composer 路径完全失效 | `src/np_composer.c:419` | **承诺破口** |
| 2 | 两套 `.aiignore` 语义不同 | `rapideditor.c:6873` vs `np_context.c:27` | 一致性 |
| 3 | 两套上下文引擎 | `rapideditor.c:5636` vs `np_context.c` | 一致性 |
| 4 | 两套任务模型（主面板不经 `np_job`） | `rapideditor.c` vs `np_job.h` | 一致性 |
| 5 | 两套补丁写入（主面板无 hunk 审查） | `rapideditor.c:6298` vs Composer | 一致性 |
| 6 | 无 tools / function calling | `src/np_openai.h` | **AI 原生天花板** |
| 7 | MCP 运行时未接线 | `src/np_mcp.h` | 完整性 |
| 8 | Skill 装了不进路由 | `src/np_skillmgr.h` | 完整性 |
| 9 | 能力门禁不在主路径 | `src/np_capability.c` | 完整性 |
| 10 | 约 1600 行死代码 | `CMakeLists.txt:116-160` | 维护成本 |
| 11 | 命名与实质不符 | 多处 UI 文案 | 诚实性 |
| 12 | 5 个模块无测试 | `np_tinytex` 等 | 质量 |

---

## P0 · 修正确性与承诺问题

### 批次 0：JSON 读取层（预计 2 天）

**要解决**：批次 3 的前置。仓库没有 JSON 解析器，三套 strstr 实现无法支撑
`tool_calls` 的数组 / 嵌套 / 内嵌转义结构。同时修掉"取第一个 `"content"`"的现存缺陷。

**改动**：

1. 新建 `src/np_json.c` / `.h`——最小只读 DOM，纯 C99、无依赖、可单测：
   ```c
   typedef enum { NP_JSON_NULL, NP_JSON_BOOL, NP_JSON_NUMBER,
                  NP_JSON_STRING, NP_JSON_ARRAY, NP_JSON_OBJECT } np_json_type_t;
   typedef struct np_json np_json_t;

   np_json_t      *np_json_parse(const char *text, size_t len,
                                 char *err, size_t err_cap);
   void            np_json_free(np_json_t *v);
   np_json_type_t  np_json_type(const np_json_t *v);
   const np_json_t *np_json_get(const np_json_t *obj, const char *key);
   size_t          np_json_len(const np_json_t *arr);
   const np_json_t *np_json_at(const np_json_t *arr, size_t i);
   const char     *np_json_str(const np_json_t *v);   /* NULL if not string */
   ```
2. **必须有界**（fail-closed）：嵌套深度上限（建议 32）、单值大小上限、
   分配失败返回 NULL 而非崩溃。不做无限递归下降。
3. `np_openai_json_get_string` 改为基于 `np_json` 的薄封装，**保持签名不变**
   （`np_maclaw` 等调用方不受影响），但语义从"第一个匹配"变为"顶层键匹配"。
4. `np_mcp_json_*` 五个函数同样改为封装，签名不变。
5. 非流式 `np_openai_chat`（`np_openai.c:215`）改走
   `choices[0].message.content` 的**结构化路径**，不再 strstr 全文。

**验收标准**：

- 新增 `scripts/test_json.c`：覆盖嵌套对象、数组遍历、内嵌转义 JSON
  （`"arguments": "{\"a\":1}"`）、`\uXXXX` 与 surrogate pair、
  畸形输入（缺引号 / 尾逗号 / 截断）、深度超限、超大值。
- **判别力验证**：构造一个 content 本身含 `"content":` 字样的响应，
  断言新实现取到正确值、旧 strstr 实现会取错（可用注释掉的旧代码做对照）。
- 深度超限 / 畸形输入必须返回 NULL 且 `err` 非空，不崩溃、不死循环。
- 129 + 新增套件全绿，六步预检全绿。

**风险**：低。纯新增模块 + 两处封装替换，签名不变所以影响面小。
但注意这是**解析响应的唯一入口**，写错会导致所有 AI 功能静默取错内容——
判别力验证不能省。

---

### 批次 1：统一 `.aiignore`（预计 0.5 天）

**要解决**：README 第 26 行承诺"`.aiignore` 可排除私密文件不进入 AI 上下文"，
但 Composer 路径上这条承诺不成立；同时两套实现语义不同，迟早会漏。

**改动**：

1. 新建 `src/np_aiignore.c` / `.h`，把 `rapideditor.c:6846-6945` 的规则实现
   （`np_ignore_rule` / `np_ignore_norm` / `np_ignore_load` / `np_ignore_check` /
   `np_wild`）整体搬出，成为唯一实现。保留 `dir/` 目录语义、`?` 通配、
   `*.ext` 后缀特化、mtime 缓存——这四项都比 `np_context.c` 版完整。
2. 删除 `src/np_context.c:27-101` 的 `glob_match` / `np_ignore_create` /
   `np_ignore_destroy` / `np_ignore_matches`，改为 `#include "np_aiignore.h"` 转发。
3. **补 `is_dir` 参数**（复核修正 F）：`np_context.h` 的
   `np_ignore_matches(ig, path)` 只有 path，无法区分 `dir/` 规则。
   新模块统一为 `np_aiignore_matches(const np_aiignore_t *ig, const char *path, bool is_dir)`，
   `np_ctx_build` 在遍历片段时传入 `false`（片段来源是文件），
   `rapideditor.c` 的目录扫描传真实值。
   **不补这个参数，`dir/` 语义在 Composer 路径上依然失效**，等于只修了一半。
4. **修 `src/np_composer.c:419`**：把 `NULL` 换成从工作区根加载的 ignore 实例。
   `np_composer_t` 增加 `np_aiignore_t *ig` 字段，`np_composer_create` 接受
   root 参数或由 UI 侧 `np_composer_ui_bind` 注入。
5. `rapideditor.c` 的 `np_ignore_load` / `np_ignore_check` 调用点全部改为新模块
   （约 8 处：5630/5643/5651/6873/6907/7005/7029/7034/7067/7112/7117）。
6. **同步修 README 第 26 行**：在代码修好之前，文档不该继续对用户做错误承诺。
   改为注明生效范围（AI 助手面板与搜索生效；AI 工作台路径见 ROADMAP 批次 1）。

**验收标准**：

- 新增 `scripts/test_aiignore.c` 单测，至少覆盖：
  `dir/` 只匹配目录、`*.ext` 后缀、`?` 单字符、`#` 注释、空行、
  大小写不敏感、路径含 `/` 的后缀匹配、规则数超限。
- **判别力验证**：临时把 `np_composer.c:419` 的 ignore 参数改回 `NULL`，
  新增的 Composer 用例必须 FAIL；恢复后全绿。这一步不能省——
  v1.3.14 的 OCR 布局 bug 就是"文件在包里但运行时找不到"，同类错误必须有用例能抓。
- 129 + 新增套件全绿，六步预检全绿。

**运行期证据**：AI 工作台面板的上下文预览里，被 `.aiignore` 命中的文件不再出现。

**风险**：低。纯规则搬迁 + 一处参数修正 + 一处签名扩展。

---

### 批次 2：清理死代码（预计 0.5 天）

**要解决**：约 1600 行编译进产物但 `src/` 下零引用的代码。

**删除**（整文件）：

| 文件 | 行数 | 理由 |
|---|---|---|
| `src/np_index.c` / `.h` | 213 | 索引 + 门禁 + 指标，21 符号全部零引用；**由 `np_capability` 取代** |
| `src/np_extlife.c` / `.h` | 347 | 11 符号零引用 |
| `src/np_ooxml_write.c` / `.h` | 300 | 8 符号零引用；**见下方产品决策** |
| `src/np_gapdetect.c` / `.h` | 301 | 8 符号零引用 |
| `src/np_bintools.c` / `.h` | 264 | 9 符号零引用 |
| `src/np_fmtdiff.c` / `.h` | 176 | 13 符号零引用 |

**部分删除**：

- `src/np_integrity.c`：保留 `np_crc32` / `np_sha256*`（21 个文件在用），
  删除 `np_guard_begin/check/free`、`np_digest_compute/equal`、`np_protected_make`
  及 `np_guard_result_name`。
- `src/np_filesafety.c`：保留 `np_fs_decide` / `np_fs_reason` / `np_fs_decision_name`
  （`np_review_panel.c` 在用），删除 `np_audit_*` 全套。

**两处需要明确的产品决策**（不是纯清理）：

- `np_ooxml_write` 是 **OOXML 写回**能力。README 里 F2 结构树是只读的，
  删掉它意味着**放弃"直接写回 .docx/.xlsx/.pptx"这条路**。
  如果这是有意的（保持只读定位），在 ROADMAP 里记一句，避免以后有人重新引入。
- `np_index` 与 `np_capability` 的 X2 路由预算功能重叠。删除是对的，
  但同样要记一句"由 np_capability 取代"。

**同时**：`CMakeLists.txt` 的 `RE_SOURCES` 移除对应条目；
`scripts/run_tests.ps1` 移除对应套件（`test_s0_index`、`test_x5_gapdetect`、
`test_f7_fmtdiff`、`test_x8_bintools`、`test_x12_extlife`，均已确认存在）；
`np_aitool.h` 注释里提到 `np_gapdetect` 的那句要改。

**验收标准**：

- 六步预检全绿（这一步会自然暴露遗漏的引用）。
- 产物二进制体积下降可量化（记录删除前后的 size 作为证据）。
- **不要顺手"接线"这些模块**。要么删，要么单独立项。历史上"先留着万一要用"
  的代码最后都变成了永久负担。

**风险**：低，但删除前必须逐符号确认。可用手法：对每个待删符号跑
`grep -rn "\b<符号>\b" src/ scripts/`，确认除自身外零命中。

---

## P1 · 收敛架构

### 批次 3a：非流式 tool_calls + 工具执行分发（预计 3-4 天）

**前置**：批次 0（JSON 读取层）。

**要解决**：AI 原生的入场券。不加则 MCP / Skill / capability 永远只能做配置面板——
模型无法主动调用任何编辑器能力。

**改动**：

1. `src/np_openai.h` / `.c` 增加：
   ```c
   typedef struct {
       char name[64];
       char description[256];
       char parameters_json[2048];   /* JSON Schema */
   } np_llm_tool_t;

   typedef struct {
       char id[64];              /* tool_call_id，原样带回 */
       char name[64];
       char arguments[4096];     /* 内嵌 JSON 字符串，已反转义 */
   } np_llm_tool_call_t;

   bool np_openai_chat_tools(const char *base_url, const char *api_key,
                             const char *model, const char *prompt,
                             const np_llm_tool_t *tools, size_t ntools,
                             np_llm_tool_call_t *out_calls, size_t *out_ncalls,
                             char *out_text, size_t out_cap,
                             char *err, size_t err_cap);
   ```
   响应解析必须走 `np_json` 遍历 `choices[0].message.tool_calls` 数组，
   处理 `finish_reason == "tool_calls"`，把 `tool_call_id` 原样带回
   用于下一轮 `role: "tool"` 消息。
2. **工具执行分发表**（复核修正 D）——`np_registry_route` 只返回 id 字符串数组，
   不含执行入口，批次 6/7 接进来的工具会没有统一调用面。
   在新模块 `src/np_agent_loop.c` 里建**独立的** id → 执行函数表：
   ```c
   typedef bool (*np_tool_exec_fn)(const char *args_json,
                                   char *out, size_t out_cap,
                                   char *err, size_t err_cap, void *user);
   bool np_agent_loop_bind(const char *tool_id, np_tool_exec_fn fn, void *user);
   ```
   **不要把 exec 绑定进 `np_capability`**——它的头文件明确承诺
   "Pure C99, unit-testable without network or LLM"，绑执行会破坏这个性质，
   而且 `np_tool_desc_t` 没有 user-data 指针。路由与执行分离。
3. **多轮循环**放 `np_agent_loop.c`：模型 → tool_calls → 本地执行
   （执行前过 `np_tool_eligible` 门禁）→ tool 结果回灌 → 继续，
   直到无 tool_calls 或达到轮次上限（默认 8）。
4. 工具清单来源统一走 `np_registry_route`（`np_capability.c`），不再由各模块自备。

**验收标准**：

- 新增 `scripts/test_openai_tools.c`：mock 服务器返回**两个** tool_call，
  断言请求体含 `tools` 数组、两个调用都被解析出 `name` / `arguments` / `id`
  （单条解析不算通过——这正是 strstr 方案会漏的场景）。
- 新增 `scripts/test_agent_loop.c`：mock 一个"先调工具再回答"的两轮场景，
  断言工具被调用一次、结果被回灌、最终拿到文本。
- **判别力验证**：把 `tools` 字段从请求体去掉，mock 侧断言失败。
- 轮次上限、工具执行失败、模型返回畸形 JSON 三种情况必须 fail-closed，
  不无限循环、不静默吞错。
- 未在分发表里绑定的 tool id 被模型请求时必须**拒绝并报错**，不能静默跳过。

**风险**：中。批次 0 完成后风险可控。

---

### 批次 3b：流式 tool_calls 增量拼接（预计 2 天）

**要解决**（复核修正 A）：初版建议"流式作为后续增量"，但**主面板走的就是流式**
（`rapideditor.c:5981` 的 `np_openai_chat_stream`，非流式只是 5990 行的 fallback）。
`np_sse_line`（`np_openai.c:266`）每行只找 `"content"`，tool_calls 的 delta 里
没有 content → `return true` **静默丢弃整行**。

所以只做 3a 的话，agent loop **无法接入用户最常用的 AI 面板**。两个选择：

| 方案 | 代价 |
|---|---|
| **A. agent 模式走非流式** | 实施快，但用户最常用的路径上失去流式体验，长任务会显得卡死 |
| **B. 做 delta 拼接**（本批次） | 多 2 天，但 agent 能力能进主面板 |

建议 B。如果选 A，必须在 README 和面板文案里明说"agent 模式不流式"，
不能让它悄悄降级。

**改动**：

1. `np_sse_state` 增加 tool_call 累积器：按 `index` 分桶，
   `id` / `function.name` 首次出现时写入，`function.arguments` **跨 chunk 追加**。
2. `np_sse_line` 改为走 `np_json` 解析整行，区分三种 delta：
   有 `content` → 走现有文本路径；有 `tool_calls` → 走累积器；
   `finish_reason == "tool_calls"` → 收尾。
3. 累积器有界：单条 arguments 上限（建议 64 KB）、tool_call 条数上限（建议 16），
   超限 fail-closed 并标记 truncated。
4. 好消息：`np_maclaw_llm_chat_stream` 委托给 `np_openai_chat_stream_url`
   （`np_maclaw.c:354`），**流式是单一实现**，改一处覆盖两个后端。

**验收标准**：

- mock 一个把 `arguments` 拆成 5 个 SSE chunk 的响应，断言拼接结果与
  一次性返回的**逐字节相同**。
- chunk 顺序错乱 / 重复 index / 超限三种情况 fail-closed。
- 六步预检全绿。

**风险**：中。SSE 边界情况多（网络分片不保证按行切），需要注入式 chunk 切分测试。

---

### 批次 4：主 AI 面板迁到 `np_job`（预计 2-3 天）

**要解决**：`np_job.h` 的 23 个 API 只有 Composer 在用，主面板走自研
`ai_done`/`ai_cancel` 状态机，导致预算、provenance、取消、回滚在用户最常用的
路径上全缺。

**改动**：

1. `notepad` 结构里的 AI 状态（`ai_done` / `ai_cancel` / `ai_result` /
   `ai_stream_len` / `ai_error`）改为持有一个 `np_job_t *ai_job`。
2. `np_ai_start` / `np_ai_worker` / `np_ai_openai_worker` / `np_ai_maclaw_worker`
   四个函数改为驱动 Job 状态机：`np_job_create` → `queue` → `start` →
   `set_progress`（流式回调里更新）→ `finish`/`fail`/`cancel`。
3. **track / kind 映射**（复核修正 C）——`np_job_create` 签名是
   `(id, track, kind, budget, prov)`，而 `np_job_kind_t` 的 7 种
   （TEXT_PATCH / BYTE_PATCH / FORMAT_PATCH / ANALYZE / SEARCH / INSTALL / DECOMPILE）
   **没有"纯生成/问答"**。AI 面板的润色 / 翻译 / 解释 / 续写无处可归。
   需要决策：
   - 扩 `np_job_kind_t` 加 `NP_JOB_KIND_GENERATE`（动 `np_contract.h`，
     影响 Composer 与所有 job 测试）；
   - 或归到 `NP_JOB_KIND_ANALYZE`（不改契约，但语义不准确，审计时会混淆）。

   建议前者，并在 `np_job_kind_name` 补上名字。
4. **provenance 的 model 字段**（复核修正 B）——`np_provenance_t` 只有
   `tool[80]` / `source[160]` / `sha256[65]` / `revision`，**放不下 model**。
   需要决策：
   - 扩 `np_provenance_t` 加 `char model[128]`（动 `np_contract.h`）；
   - 或编码进 `source`，如 `"provider:deepseek model:chat"`（不改契约，
     但下游解析要约定格式）。

   建议前者——provenance 是审计依据，拼字符串迟早要拆。
5. `np_budget_t` 从配置读取（新增 `ai_max_output` / `ai_max_context` /
   `ai_timeout_ms` 三个 config 键，默认沿用现有 64 KB / 180 s）。
6. **取消的状态机时序**：`np_job_finish/fail/cancel` 返回 bool 且
   "合法转换被强制"。三个 worker 的取消请求必须落在 `NP_JOB_RUNNING` 窗口内，
   否则 `np_job_cancel` 会静默返回 false——表现为"点了停止没反应"。
   取消标志要在 `np_job_start` 之后、`finish/fail` 之前生效。
7. **运行时开关**（复核补充）：新增 config 键 `ai_use_job`（默认 on）。
   出问题能一键退回旧状态机，不靠回滚 commit。

**验收标准**：

- 129 单测全绿（`test_agent` / `test_ai` 可能需要跟着改）。
- 手动验证：发起请求 → 点"停止"→ Job 状态为 `NP_JOB_CANCELLED`，
  面板显示"已停止"而非"失败"（README 第 31 行已有这个承诺，不能回归）。
- 超长输出截断时状态为 `NP_JOB_SUCCEEDED` + 截断标记，不误报失败。
- **取消时序用例**：在 `CREATED` / `QUEUED` / `RUNNING` / 终态四个阶段
  各发一次取消，断言前三个能取消、终态被拒绝且不改变状态。
- 六步预检全绿。

**运行期证据**：AI 面板状态区显示 Job id 与当前状态；日志里能看到
provenance 四元组（backend / model / revision / sha256）。

**风险**：中。触及 AI 面板主路径，是用户最常用的功能。必须单独一个 commit，
不要和批次 3 混在一起。

---

### 批次 5：主面板接 `np_ctx_build`（预计 2 天）

**要解决**：三轨预算与结构化审计在用户最常用的路径上不生效，
主面板用硬编码的 4000 字节/标签、40 条命中、64 KB 总上限。

**改动**：

1. `np_ai_refresh_sources`（`rapideditor.c:5636`）改为构造
   `np_ctx_fragment_t` 数组，交给 `np_ctx_build`，不再手工 `np_ctx_app` 拼接。
2. `ai_ctx_summary` 改由 `np_ctx_audit_t.audit` 填充，
   保留"本次发送：X + 其他标签页(N) + … · 约 N KB（过长内容已截取）"的现有文案格式
   （用户已习惯），但数据来源换成结构化审计。
3. 三轨预算从 config 读取（新增 `ctx_max_chars` / `ctx_max_bytes` / `ctx_max_paths`），
   默认值沿用 `np_ctx_default_budget()`。
4. 二进制轨片段改走 `np_ctx_binary_limit` 的 16 字节对齐截断，
   替换现在的 `NP_MIN(d->len, 4096)` 硬切。
5. **运行时开关**：新增 config 键 `ai_use_ctx_engine`（默认 on），可退回旧拼接逻辑。

**验收标准**：

- 新增用例：构造一个超预算的多片段上下文，断言 `audit.bytes_dropped` 非零、
  `audit.fragments_truncated` 计数正确、截断位置落在语义边界。
- 发送前预览显示的内容与实际发送的字节**逐字节一致**（现有承诺，不能回归）。
- 六步预检全绿。

**运行期证据**：上下文预览里的字节数与 `audit.total_chars` 一致。

**风险**：中。`np_ai_refresh_sources` 在 UI 线程跑，要保证 `np_ctx_build`
不引入明显卡顿（当前实现是纯内存拷贝，预期无问题，但需实测大文档）。

---

### 批次 6：接线 MCP 运行时（预计 2-3 天）

**前置**：批次 3a（tools + 执行分发）。没有调用方时接线等于无用功。

**要解决**：`np_mcp_call` / `discover` / `health_check` / `sanitize` /
`set_tool_enabled` / `set_allow_write` 主程序零调用。配了服务器也不会被发现和调用。

**改动**：

1. `np_mcp_dialog` 增加"立即发现"按钮 → `np_mcp_discover`；
   应用启动时对 enabled 服务器各跑一次。
2. 周期健康检查：`np_frame` 里按间隔（默认 60 s）对 enabled 服务器跑
   `np_mcp_health_check`，失败累加 `fail_streak`，UI 显示"降级"。
3. 工具清单汇入 `np_registry`，并绑定到批次 3a 的执行分发表。
4. **风险与权限推导规则**（复核修正 E）——`np_tool_desc_t` 有 16 个字段，
   MCP 的 `tools/list` 只给 name / description / inputSchema。
   映射必须 fail-closed：
   - **id 命名空间**：`mcp:<server-id>:<tool-name>`，防跨服务器重名撞车。
   - **risk 推导**：从工具名与 description 匹配写/执行/网络关键词；
     **匹配不出就按 `NP_RISK_EXEC`（最高风险）处理**，不是按只读处理。
   - **scopes 推导**：同理，推导不出就给 `NP_SCOPE_NONE` + `authorized = false`，
     需用户显式授权。
   - **注册失败即拒绝**：`np_registry_register` 遇无效 desc 返回 false 时，
     不得降级注册成低风险工具。
5. `np_mcp_call` 的返回值**必须**过 `np_mcp_sanitize` 再进模型上下文
   （不可信输出清洗），这一点不能省。
6. `allow_write` 为 false 的服务器，其写工具在 registry 里标 `NP_RISK_WRITE`
   且默认 `authorized = false`。

**验收标准**：

- 新增 `scripts/test_mcp_runtime.c`：注入式 transport，断言 discover 能解析
  `tools/list`、call 能发 `tools/call`、sanitize 会脱敏输出里的疑似密钥。
- **判别力验证**：把 sanitize 调用去掉，密钥脱敏用例必须 FAIL。
- **风险推导用例**：注册一个名字含 `write` 但 description 为空的工具，
  断言它**不是** `NP_RISK_READONLY`；注册一个完全无法判断的工具，
  断言它默认 `authorized = false`。
- 写工具在 `allow_write = false` 时调用必须被 registry 拒绝（fail-closed）。
- 六步预检全绿。

**风险**：中。涉及子进程 spawn（stdio transport）与网络（HTTP transport），
要确认 `np_sandbox.c` 的策略覆盖得到。

---

### 批次 7：Skill 与能力门禁接入主路径（预计 2 天）

**前置**：批次 3a。

**改动**：

1. `np_skill_list` / `np_skill_find` 汇入 `np_registry`，标 `NP_TOOL_SKILL`，
   并绑定执行分发表（Skill 的执行入口需确认——当前 `np_skill_*` 只有安装/列举，
   **没有"运行一个 Skill"的函数**，这一批可能需要先补执行语义）。
2. `np_skill_set_enabled` / `np_skill_uninstall` 在 UI 暴露（当前只有 install）。
3. 主 AI 面板的工具清单改走 `np_registry_route`，不再硬编码。
4. `np_registry_set_authorized` / `set_health` 由 UI 暴露（当前只有 composer 在写）。

**验收标准**：

- 装一个 Skill → 在 registry 里可见 → agent loop 能路由到它。
- 停用后路由结果不含该工具。
- 六步预检全绿。

**风险**：低到中。风险在第 1 条——如果 Skill 没有执行语义，
这批会从"接线"变成"设计新能力"，工期需要重估。开工前先确认。

---

## P2 · 诚实性与文档

### 批次 8：UI 文案与命名对齐实质（预计 1 天）

**要解决**：三处名不副实会让用户误判能力。

| 当前名称 | 现状 | 建议 |
|---|---|---|
| 「AI 工作台（任务表单）」 | 只解析 4 种固定语法，不调模型 | 短期加副标题"（规则式 · 不调用模型）"；长期按 C1 模式接主面板 |
| 「本地 Agent 会话（C2）」 | 消息记录器，无模型参与 | 改名「会话记录与写门禁（C2）」或接 agent loop |
| 「AI 选择工具（T6）」 | 规则挑选 + 剪贴板回填 | 标注"AI 决策需外部回填" |
| 「MCP 工具服务器」 | 只有配置 CRUD | 批次 6 完成后恢复原名；未完成前标"（配置管理）" |

**验收标准**：每个"AI"字样的入口都能一句话说清 AI 在哪里参与。
做不到的就不该带"AI"二字。

**风险**：无。纯文案。

---

### 批次 9：README 补全（本次已完成）

`README.md` 的「功能特性」原本只覆盖编辑器基础能力，约 70% 的已实现能力对用户不可见。
本次已补齐：AI 协作面板组、二进制/逆向分析、知识检索与工具扩展、文档格式智能、
质量门禁。补写原则：**每一项都有代码依据**（菜单项 / 面板函数 / 模块符号），
并且标注了哪些能力需要外部 AI 配合。

已复核确认准确：15 个 `--panel` id、`c4-checkpoints` 目录名、4 个 E2E 与
payload-check 的 Job 描述。

**待修**（并入批次 1）：第 26 行 `.aiignore` 的生效范围仍是对用户的错误承诺。

后续维护要求：新增面板或菜单项时同步更新 README，否则文档会再次脱节。

---

### 批次 10：补测试（预计 2 天）

**要补的模块**（已确认存在且被测试引用数为 0）：

| 模块 | 重点 |
|---|---|
| `np_tinytex` | 引擎探测、路径解析、缺失降级 |
| `np_synctex` | 正反向同步的行列换算 |
| `np_updater` | 版本比较、下载校验、切换失败回滚 |
| `np_templates_online` | URL 构造、列表解析、失败降级 |
| `np_preview` | 文件类型 → 预览形态路由 |

**验收标准**：每个模块至少有一个"输入非法 → fail-closed"的用例。
`np_updater` 必须覆盖"下载到一半断网"和"校验和不匹配"两种情况。

**风险**：低。`np_updater` 涉及网络，用注入式 transport 测试。

---

## 排期建议

```
批次 0 (JSON 层)   ────→ 批次 3 的前置，先做
                         ↓
批次 1 (.aiignore) ─┐
批次 2 (死代码)     ─┴─→ P0，可并行，1 天内完成
                         ↓
批次 3a (tools+分发) ──→ 架构关键路径
                         ↓
批次 3b (流式拼接)  ──→ 决定 agent 能力能否进主面板
                         ↓
        ┌────────────────┼────────────────┐
批次 4 (Job)      批次 5 (ctx)      批次 6 (MCP)
        └────────────────┼────────────────┘
                         ↓
批次 7 (Skill)  →  批次 8 (文案)  →  批次 10 (测试)
```

**原则**：

- **批次 0 是新的最前置项**。没有 JSON 读取层，批次 3 写不了——strstr 方案
  处理不了 tool_calls 的数组、嵌套与内嵌转义。
- 批次 3a 是分水岭。在它完成之前，MCP / Skill / capability 的接线都没有意义
  ——没有调用方。所以不要先做批次 6。
- **批次 3b 不是可选项**。主面板走流式，跳过它等于 agent 能力进不了主路径。
  如果决定跳过，必须在 UI 和文档里明说降级，不能让它悄悄失效。
- 批次 4、5 会触及 AI 面板主路径，**各自单独 commit**，不要合并。
  这条路径是用户最常用的，出问题最难定位。两批都要带运行时开关。
- 每一批都跑完整六步预检，不接受"本地增量构建通过"。
  v1.3.13 连删三次 tag 的教训就是增量构建察觉不到缺口。

---

## 不做的事

- **不做 minimap / 皮肤系统 / 自定义 CSS**（`docs/UI_PLAN.md` 已明确克制）。
- **不重写 Composer 的意图解析器**。它作为"规则式快速通道"有价值，
  缺的是接模型，不是换实现。
- **不在批次 3a 之前动 MCP / Skill**。没有 tools 支持时接线等于做无用功。
- **不把工具执行绑进 `np_capability`**。它的头文件承诺"纯 C99、无网络无 LLM 可单测"，
  绑执行会破坏这个性质。路由与执行分离。
- **不追求"所有模块都接 AI"**。只读分析类模块（DC3 类型推断、DC4 控制流还原、
  R4 二进制摘要）用本地启发式是**正确选择**，不需要模型参与。
  判断标准是"这个任务人做要多久"——机械推断不需要 AI，语义理解才需要。

---

## 实现状态（2026-12-05）

路线图所列批次 0 / 1 / 2 / 3a / 3b / 4 / 5 / 6 / 7 / 8 / 10 均已落地，
`cmake --build build` 与 `scripts/run_tests.ps1` 全绿。新增交付物：

| 批次 | 新增/改动 | 验证 |
|---|---|---|
| 0 | `src/np_json.c/.h`、`scripts/test_json.c`；`np_openai.c` 全面改走 DOM | `test_json: 63 checks` |
| 1 | `src/np_aiignore.c/.h`；Composer 与 `np_context` 共用同一实现 | `test_aiignore: 29 checks`、M3 判别力用例 |
| 2 | 删除 6 个无调用方模块；测试注册同步 | 全量测试 |
| 3a | `src/np_agent_loop.c/.h`、`scripts/test_openai_tools.c`、`test_agent_loop.c` | 21 / 24 checks |
| 3b | 流式 tool_calls 增量拼接、`scripts/test_stream_tools.c` | 11 checks |
| 4 | 主 AI 面板 Job 化、`NP_JOB_KIND_GENERATE`、provenance.model | `test_s0_job`、配置键一致性 |
| 5 | `np_ctx_build` 接主面板、`ai_use_ctx_engine` 回退开关、三轨预算配置 | `test_s0_context` 超预算/UTF-8 边界用例 |
| 6 | `src/np_mcp_runtime.c/.h`、`scripts/test_mcp_runtime.c`、HTTP transport、发现/健康/授权 UI | 47 checks |
| 7 | `src/np_skill_runtime.c/.h`、`scripts/test_skill_runtime.c`、Skill 启停/卸载 UI、AI 面板工具清单走 registry | 22 checks |
| 8 | C2 / T6 / AI 工作台 / MCP 面板文案按真实能力对齐 | 人工核对 |
| 10 | `scripts/test_batch10.c`（注入 np_net 传输），5 个此前无测试的模块各含 fail-closed 用例 | 27 checks |

### 与设计的偏差（均为有意为之，已在代码中标注）

1. **批次 2**：`np_gapdetect.c` 已删，但 `np_gapdetect.h` 中的 `np_gd_signal_t`
   仍被 `np_skillsearch` / `np_x3api` / `rapideditor.c` 使用，故保留头文件。
   `np_guard_*` / `np_protected_make` / `np_audit_*` 虽无生产调用方，仍被安全测试覆盖，保留。
2. **批次 5**：`np_ctx_build` 的文本截断增加了语义边界回退（换行/空白/UTF-8 字符边界），
   避免按字节切断中文；实现位置在 `np_context.c::text_semantic_boundary`。
   二进制片段改用 `np_ctx_binary_limit` 的 16 字节对齐窗口。
3. **批次 6**：MCP stdio transport 仍 fail-closed——UI 线程不 spawn 未验证命令；
   HTTP transport 走 `np_net_post_json`，并先过 `np_mcp_domain_allowed` 与
   `np_sb_check_url`。**发现与健康检查已迁后台 worker**（`np_mcp_net_start` /
   `np_mcp_net_worker` / `np_mcp_net_poll`，复用 `NP_BEGIN_THREAD` 模式）：
   启动、手动「立即发现」、60s 周期健康检查、停用后重新启用四条路径全部
   worker 化，UI 帧只轮询 `mcp_net_done` 标量；worker 期间禁用授权勾选避免
   与 `sync` 的 registry 重建竞争。唯一保留同步的是「测试发现 + 健康检查」
   按钮——单服务器、用户显式触发、默认 15s 超时，可接受。退出时 bounded
   wait（<=15s）确保 destroy 不与 worker 的 registry 写入竞争。
4. **批次 7**：Skill 没有"运行入口脚本"的实现——`np_skill_runtime` 的"执行"
   仅把已安装 SKILL.md 的**指令文本**有界、去控制字符后送入模型上下文，
   不执行 `entry`。这是刻意的安全边界，风险仍按 `NP_RISK_EXEC` 分类。
5. **批次 10**：`np_updater` 的"下载中断/校验和不匹配"未做注入式用例；
   当前覆盖的是"未下载任何资产时 `np_updater_install()` 必须返回 false"。
   该缺口保留在此，不冒充已验证。

### 判别力验证记录

- 去掉 `np_mcp_call` / `np_mcp_runtime_exec` 的 sanitize，`test_mcp_runtime` 的
  邮箱/手机号脱敏断言会失败。
- 从 `np_mcp_runtime_sync` 移除 registry 撤销逻辑，禁用工具与健康降级两条
  路由断言会失败。
- 禁用 Skill 后不同步 registry，`test_skill_runtime` 的路由与 invoke 断言会失败。

**MCP worker 化的验证边界（如实标注）**：此改动只在 `rapideditor.c` 的 UI
线程内接线（worker 状态字段非独立模块），129 单测与 E2E 覆盖不到「UI 是否
真的不阻塞」。已验证的是六步预检全绿（编译 + 回归 + 进程级 E2E）；
未验证的是**运行期响应性**——需手工配一个高延迟 HTTP MCP 服务器（>15s 超时），
点「立即发现」后确认界面仍可交互、对话框显示「正在后台发现…」，完成后
toast 才出现。这一条不能因为测试全绿就当作已验证。
