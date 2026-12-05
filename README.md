# RapidEditor

一个跨平台的多标签记事本 / 源码编辑器，核心为 C99，基于 [CUI](https://github.com/yappologistic/CUI) 即时模式 UI 库。原生窗口后端：Windows (Win32)、macOS (Cocoa)、Linux (X11)、Android 平板 (SDL2/NativeActivity，实验性)。HTML 内嵌预览的原生桥接层按平台使用 C++ / Objective-C++（见下）。

## 功能特性

> **关于「AI」二字的范围说明**：本程序里只有部分能力真正调用模型——AI 助手面板、
> 语义搜索 / 工作区问答、行内补全、文档专属智能（C1）。其余标着「AI」的模块
> 目前是**本地启发式 + 剪贴板中转**（复制上下文 → 交给外部 AI → 回填），
> 文中均已逐项注明。架构收敛计划见 `docs/ROADMAP.md`。

- **多文档编辑**：新建 / 切换 / 关闭 / 拖拽排序标签页，`Ctrl+T` / `Ctrl+W` / `Ctrl+Tab` / `Ctrl+1..9`。
- **语法高亮**：按扩展名 / 文件名 / shebang 自动识别 C、C++、JS/TS、Python、Rust、Go、JSON、Shell、SQL 等常见语言，可手动覆盖。
- **EditPlus 风格界面**：可拖动的工作区侧栏（目录 / 文档 / 最近文件）、文档标签、可拖动的输出面板（查找结果 / 消息日志）、信息丰富的状态栏。
- **现代专业视觉**：程序名与图标集成在系统标题栏 / 任务栏，工具栏提供密度切换与 F1 帮助；文档面包屑、查找结果徽标、TEXT/HEX 状态标记；紧凑 / 舒适 / 宽松三档界面密度、深浅主题与「跟随系统主题」均可持久化；空白会话显示带最近文件快捷入口的欢迎页。
- **统一预览面板**（`Ctrl+Shift+P` 折叠 / 展开）：左侧编辑、右侧预览，可拖动分隔条；按文件类型自动切换——
  - **Markdown**：右侧实时渲染（标题 / 列表 / 代码块 / 表格 / 任务项等），随编辑即时更新；支持行内 `$...$` 与块级 `$$...$$` 数学公式（常用 TeX 符号转 Unicode），以及 ```` ```mermaid ```` 流程图（`graph/flowchart TD|LR`，节点 + 箭头 + 连线标签）原生预览；
  - **LaTeX / PDF**：用 TinyTeX / TeX Live 的 `xelatex`（或 `pdflatex`）编译成 PDF，再用 poppler 逐页渲染为图片，在面板内翻页 / 查看；保存时自动重编译，也可点「重新编译」；直接打开 `.pdf` 文件亦可在面板内预览；
  - **HTML**：程序内建 loopback HTTP 服务器提供当前目录，**真正的浏览器直接内嵌在右侧预览面板**（与编辑器同窗口，随分隔条 / 折叠联动）。各平台使用系统自带内核、无需打包沉重运行时：Windows 用 WebView2（Edge 内核，仅带一个 ~190 KB 的加载器）、macOS 用 WKWebView、Linux 用 WebKitGTK。系统内核缺失时面板给出提示，并可一键在系统默认浏览器打开。
  - 外部工具（TeX 引擎 / poppler / 浏览器）均为可选依赖，缺失时面板给出明确提示，不影响编辑功能。
- **大文件支持**：动态缓冲区 + 行索引缓存 + 增量撤销，可完整打开、编辑、保存 100 MB 级 / 百万行文本。
- **中文友好**：系统 CJK 字体 fallback、按真实字形 advance 计算的光标 / 选区 / 点击定位，UTF-8 / UTF-8 BOM / UTF-16 / ANSI(GBK) 读写，中文路径命令行与拖放。
- **常用编辑能力**：查找（大小写敏感、全词匹配可选）/ 替换（逐个或全部）/ 转到行、行号、缩进参考线（光标嵌套层级高亮，可关）、撤销重做、复制粘贴、Tab 缩进、括号高亮、复制当前行（`Ctrl D`）、上下移动选中行（`Alt Up/Down`）、插入日期时间、明暗主题、字号调节、CRLF/LF 切换、未保存关闭保护。
- **AI 助手**：右侧常驻面板与选区内联快捷按钮，支持润色、翻译、检查、解释、续写和模板生成；按文件类型自动选择提示词，流式显示输出并可停止 / 重试；改写结果支持逐处接受 / 拒绝后再写入，并保留每个文档的 AI 历史。AI 返回整段被代码围栏包裹时会自动剥离（仅对写入文档的结果，问答保留原样）。可自定义 AI 动作（常用指令一键调用）并在右键菜单使用；LaTeX 编译失败时可将编译日志交给 AI 分析，修复结果走同一套逐处确认流程；回答类结果可插入光标处或复制。**行内补全**（AI 面板可开关）：输入停顿后（防抖时长 1~3 秒可选），AI 在光标处给出灰色续写建议，Tab 一键接受（作为一步可撤销编辑），Esc 或继续输入即消失；`Alt+\`、工具条「补全」按钮或右键菜单可随时手动触发；建议支持多行（首行后显示 …+N 行标记，Tab 接受全部）；仅使用 OpenAI 兼容后端（独立轻量参数：短超时快速失败），短小建议、静默失败、不打扰输入。
- **可控上下文**：默认只发送当前选区；可勾选附带其他已打开标签页、当前查找 / 目录搜索结果，发送前显示本次包含的内容与大小估算，过长内容会标注截取位置。内嵌 AI 操作与编译错误修复不会带入这些额外来源。
- **隐私与安全**：服务商 API Key 输入框以圆点显示（可点眼睛临时查看）；Windows 下用 DPAPI 按当前用户加密后写入配置，旧版明文配置自动迁移，换机器需重新填写。工作区根目录的 `.aiignore` 可排除私密文件，支持 `#` 注释、`dir/`、`*.ext` 和 `*`/`?` 通配符；当前在 AI 助手面板、AI 工作台（Composer / 上下文构建）、语义搜索与目录搜索中统一生效。
- **AI 语义搜索**：在「在文件中查找」对话框用自然语言描述想找的内容，AI 从工作区候选文件里筛选相关位置。结果沿用「文件搜索」面板，显示真实文件名、原文代码行和可跳转行号（原文从本地文件读回，不用 AI 编造的片段）；支持停止、失败提示，三种 AI 后端通用。**工作区问答**：切到问答模式后，AI 会基于同一批候选文件直接回答问题，回答下方列出带行号的引用、点击即跳转，防幻觉机制与搜索一致。
- **智能粘贴**：编辑器工具条 / 右键菜单一键识别剪贴板中的表格（Excel 单元格 / CSV / TSV，按文档生成 Markdown 或 LaTeX 三线表）、JSON（格式化缩进）与日志（提取错误 / 警告摘要）；转换前可预览，随时选择「原样粘贴」。
- **草稿恢复**：未保存文本定期写入配置目录，下次启动自动恢复；命名文件保留原路径并继续标记为未保存。
- **本地 OCR**（D1 视觉分析后自动执行）：随包附带 RapidOCRLite 引擎与 PP-OCRv6 det/rec small 模型，对图片文字生成带置信度与坐标的上下文卡注释；Windows / macOS（Intel + Apple Silicon）/ Linux（x86_64 + aarch64）均支持，不联网、不上传；运行时缺件自动降级为像素摘要，不影响视觉分析本身。Android 无官方引擎 ABI，保持降级。
- **可靠性**：单次 AI 请求只替换「实际发送给 AI 的那段文本」，超过 64 KB 的内容不会被删掉尾部；「补全续写」始终插入到光标处；主动「停止」与超长输出截断会给出准确状态，不误报为失败；后台任务不再累积系统句柄。自定义服务商在获取模型 / 测试连接期间可安全编辑表单，旧请求结果不会写错到别的条目。**AI 改写与智能粘贴都可被 `Ctrl+Z` 撤销**（作为一次正常编辑步骤写入编辑器历史，不会污染撤销偏移）；逐处 Diff 的接受 / 拒绝按钮在新生成结果上正常可用；草稿快照与其原始路径 / 编码一起保存，异常退出后也能正确恢复而不会写错文件；AI 语义搜索运行期间清空结果不会引发两轮搜索并发写坏数据。
- **编辑器字体**（视图 → 编辑器字体）：内置 5 款 SIL OFL 开源编程字体（JetBrains Mono、Cascadia Code / Mono、Source Code Pro、IBM Plex Mono），也可加载本机任意 TTF/OTF 字体文件；切换即时生效、中文 CJK fallback 自动保留，选择随配置持久化。
- **十六进制编辑**（010 Editor 风格）：二进制文件自动以十六进制模式打开（含 NUL 或大量控制字节即判定），偏移列 + 16 字节行 + ASCII 三段视图；点击 / 拖选字节、方向键与翻页移动、直接键入十六进制覆盖光标字节、`Ctrl+C` 复制选区为十六进制 / `Ctrl+Shift+C` 复制为 ASCII、`Ctrl+G` 转到偏移；文本 ↔ 十六进制模式可随时互切（「文件」菜单或工具栏），保存原样写回字节。  
  - **字节序列查找**（`Ctrl F`）：按十六进制（`1F 2E CC`）或 ASCII 文本查找，命中自动滚动到视野并选中，`F3` 找下一个。
- **在文件中查找**（`Ctrl+Shift+F`）：对整个目录递归搜索（支持 `*.c;*.h` 文件类型过滤；大小写敏感与全词匹配开关与编辑器查找共享并持久化），结果按文件 / 行号列出，点击直接打开并跳转；自动跳过 `.git`、`node_modules`、`build` 等构建目录。
- **文本转换**（编辑 → 转换）：选区大小写转换（无选区时转光标所在词）、选区行排序、去除相邻重复行、删除空行、剪裁行尾空白、Tab 转空格、行首空格转 Tab、合并选中的行、转到匹配的括号。
- **Cliptext 片段库**：侧栏「片段」页预置通用 / HTML / C / Python / Shell 常用代码片段，点击插入光标处。
- **配置持久化与会话恢复**：主题、字号、面板、查找词、最近文件等自动保存到用户配置目录，退出时记录打开的文件与各自的光标位置，下次启动自动恢复（未保存的内容不会被记录）。自定义服务商还可为每个服务商配置 temperature 与 max_tokens（留空使用服务默认值）。
- **安全与工具**：保存时可选保留 `文件名.bak` 备份；「工具」菜单可用系统默认程序打开当前文件、定位文件所在目录。

### AI 协作面板组（视图菜单）

以下面板与「AI 助手」共用右侧 dock 位，彼此互斥；也可在命令行用 `--panel=<id>` 直达
（`ai` / `review` / `plan` / `workbench` / `ooxml` / `b4` / `agent` / `t8` / `c1` / `c4` /
`rag` / `collab` / `mm` / `layout` / `f5`，未知 id 不猜测、直接全部关闭）。

- **补丁审查（B3）**：AI 产生的改动先成为补丁集（文本按行区间、二进制按字节偏移），
  经校验后在面板内逐处接受 / 拒绝才写入文档；写回走编辑器历史，`Ctrl+Z` 可整步撤销。
- **计划卡（M4/B2）**：把「将安装 X 并调用 Y」的工具链决策渲染成可确认的步骤列表。
- **诊断 → 修复闭环（B4）**：聚合编译日志等多来源诊断，生成修复候选，
  候选经确认后走同一套补丁审查流程。
- **AI 时间线（C4）**：AI 面板写回 / C1 改写 / 补丁审查写回前自动记检查点，
  revision 与内容快照并列记录；快照存于配置目录 `c4-checkpoints`，可搜索、重启后仍可回滚。
- **项目检索（D2 · RAG）**：对项目根建内存索引（不持久化），只读扫描白名单文本文件，
  排除 `.git` / `build*` / `vendor`；命中同时给出行级与偏移级双引用，可点击回跳。
- **协作评审（D3）**：为选区建评审线程，锚定当前 revision 与内容 SHA-256 指纹，
  并列行区间与字节偏移；文档改动后诚实降级为「摘录仍可定位 / 已失效」，评审包可经剪贴板共享。
- **多模态上下文（D1）**：只读识别图像格式与宽高、记录来源与 SHA-256 指纹；
  视觉分析把真实文件字节交给注入式解码后端，生成 8×8 亮度网格与候选上下文卡。
  像素摘要不是 OCR，也不是语义理解——OCR 见上文「本地 OCR」。
- **布局自适应（D4）**：按实时视口宽度计算断点与 dock 预算，裁决该保留哪些面板；
  **只作建议**，需点「应用推荐」才生效，不会自动改动你的面板开关。
- **格式证据回跳（F5）**：按 `file:line` / `file:0xOFFSET` / `file#struct-path` 三种语法
  定位字节区间，读回本地原文交叉校验后才展示（原文从本地文件读，不用 AI 编造的片段）。
- **文档专属智能（C1）**：Markdown 大纲改写候选、Mermaid 图源码校验与修复、
  HTML 元素定位、LaTeX `l.NN` 编译日志解析。上下文构造好后走主 AI 面板真实调用模型。
- **会话记录与写门禁（C2）**：多轮消息记录 + 写门禁登记（相对路径白名单）。
  当前**不调用模型**——用「复制会话上下文」交给本地 CLI 处理后回填。
- **审计 · 许可 · 回滚（T8）**：工具版本链、许可分级、停用与回滚候选。
- **AI 工作台（M3/B1 · 任务表单 · 规则式 · 不调用模型）**：当前是**规则式意图解析器**，识别
  「把第 N 行改成 X / 在第 N 行插入 X / 删除第 N 行 / `0xOFF` 改成 `XX XX`」四种固定语法，
  生成补丁集送入审查面板；**不调用模型**。

### 二进制与逆向分析（十六进制视图内）

二进制文档打开后，右侧面板提供以下只读分析能力。除特别说明外，结果都是**候选**，
需人工确认；写回二进制必须经补丁审查。

- **反汇编（R2）**：多架构指令解码（注入式后端，本机 `objdump` 可用时走真实解码），
  支持语法与子视图切换。
- **控制流图（R3）**：启发式识别函数边界并生成 CFG，可导出为 Mermaid。
- **符号 / 字符串 / 导入表摘要（R4）**：只读解析，不执行样本。
- **字节解释与结构化搜索（H3/H4）**：按当前选区字节给出候选解释（整数 / 浮点 / 字符串 / 指令）。
- **字节 Diff（H7）**：与对照文件逐字节比对，差异可送入补丁审查。
- **补丁影响分析（R6）**：把字节改动映射到受影响的指令 / 函数 / 块。
- **反编译桥接（DC1）**：内置启发式伪代码 + 可注入外部后端；能力经 R7 协商。
- **候选源码生成（DC2）**：函数级高级源码候选，按语言输出；候选需审查。
- **类型与签名推断（DC3）**：文本启发式 + 证据与置信度，**不写符号表**。
- **控制流结构还原（DC4）**：CFG 模式识别（if / loop / switch），带源码回跳锚点。
- **分级等价验证（DC5）**：V0–V3 门面，**fail-closed**——未验证不标等价。
- **模块级重构与依赖图（DC6）**：L3 假设，候选只读。
- **符号与调试信息融合（DC7）**：强证据优先，弱证据标为「AI / 外部声明」。
- **候选源码审查与生命周期（DC8）**：只读审查会话；写回必须走补丁 Job。
- **深度分析器扩展（R7）**：后端注册、导入解析、能力协商。
- **十六进制手动编辑撤销（H1）**：多级撤销会话，与文本轨撤销独立。
- **文本 ↔ Hex 联动（H5）**：把选区摘要与可打印串构造成上下文。
- **AI 生成二进制模板（H6）**：按样例字节摘要生成 `.bt` 模板候选。

> 上述模块中，标注「复制上下文」的部分需要把上下文交给外部 AI 处理后回填。
> 只有显式配置的 HTTP MCP 服务器会发起网络请求（受域名白名单与离线沙箱策略约束）；
> 编辑器不会自动 spawn 外部工具。

### 知识检索与工具扩展（工具菜单）

- **知识搜索源（X9 · SearchProfile）**：可配置多后端搜索源（本地文件 / HTTP / 链式召回），
  域名白名单为空即拒绝；鉴权只存引用名，明文密钥永不写入配置；命中经引用读回本地原文。
- **技能搜索与安装（X3）**：从搜索源发现 Skill / MCP，下载 → 解包 → 验装 → 篡改拒绝，
  完整闭环；配置检查清单（`np_x3check`）按 BLOCK / WARN / PASS 给出同源与凭据诊断。
- **MCP 工具服务器（X6）**：配置本地 stdio 或远程 HTTP 工具服务器，
  鉴权只存引用名（`keychain:` / `env:` / `vault:`），HTTP 域名白名单为空即拒绝，
  写工具默认禁调用。HTTP 服务器支持「立即发现并接入」与 60 秒周期健康检查；
  发现的工具以 `mcp:<server>:<tool>` 进入能力注册表，风险推导不出来时按最高风险
  处理且需显式授权，工具输出一律脱敏后才进模型上下文。stdio 传输仍 fail-closed
  （不在 UI 线程 spawn 未验证命令）。发现与健康检查目前是同步调用，多服务器时可能短暂阻塞 UI。
- **能力注册表与工具接入（X1 / 批次 6-7）**：MCP 工具与已安装 Skill 共用
  `np_registry` + `np_agent_loop`；AI 面板只把注册表路由出来的工具描述给模型。
  Skill 的「执行」是把 SKILL.md 指令文本有界送入上下文，**不运行 `entry` 命令**。
- **知识索引与 Context Pack（X10）**：自研 BM25 + 可注入向量检索，按过滤条件
  打包成 Context Pack 并做脱敏。
- **AI 特征卡（F4）**：从文档 / 数据库抽取特征卡，每条特征带证据引用可回跳。
- **结构化查询与采样分析（F6）**：只读预览 SQL 查询结果，执行前需确认。
- **二进制摘要**：符号 / 字符串 / 导入表。
- **安装分析工具（T3/T4/T7）**：按用途与架构从白名单挑选工具层
  （随包 / 已装 / 系统 / 离线提示），下载后校验哈希、装入隔离目录、版本固定可回滚。
- **AI 工具选择（T6）**：在白名单候选里生成「将自动安装 X 并调用 Y」计划，
  首次总授权后不再逐步询问；本面板只生成计划，不执行安装。
- **沙箱策略与企业离线门禁（T10）**：分析类操作的权限边界与离线模式开关。

### 文档格式智能

- **OOXML 结构树（F2）**：解析 `.docx` / `.xlsx` / `.pptx` 的 OPC 容器，
  展示部件树并支持按结构路径定位。
- **文档转换桥接**：调用 pandoc / LibreOffice headless（可选依赖，缺失时降级到内置解析），
  后端自动探测只发现不执行。
- **SQLite 只读查询（M1）**：直接打开 `.db` 文件浏览表结构与采样数据。
- **LaTeX 工具链**：TinyTeX 一键安装、在线模板库下载、主文件自动探测、
  三线表生成、源码整理、公式插入、SyncTeX 正反向跳转。

## 从源码构建

需要 CMake ≥ 3.16 与 C99 编译器（Windows: MSVC 或 MinGW-w64；macOS: Clang/Xcode CLT；Linux: GCC + X11/OpenGL 开发库）。

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
# 产物: build/RapidEditor(.exe)
```

修改代码后建议跑一次质量门禁（单元回归 + 进程级 E2E，详见 `docs/QUALITY.md`）：

```powershell
# Windows（需 MSVC）
powershell -ExecutionPolicy Bypass -File scripts\quality_gate.ps1
```

**推 tag 前必须跑完整发版预检**（干净 `git archive` 树 + 六步校验，任一失败拒绝打 tag）：

```powershell
powershell -ExecutionPolicy Bypass -File scripts\preflight_release.ps1
```

本地增量构建察觉不到「调用点已提交、配套声明留在未提交的本地」这类缺口——
v1.3.13 因此连删三次 tag。

### Android 平板（实验性）

同一份 C99 核心，经 SDL2 运行在 NativeActivity 上，面向平板外接键鼠的 Dex / PC 模式（触摸由 SDL 自动映射为鼠标，文本框自动拉起软键盘）。触摸/键鼠之外的平台差异：HTML 预览走 `SDL_OpenURL` 系统浏览器；CJK 字体回退取 `/system/fonts/NotoSansCJK*`；文档默认存放在应用私有目录 `files/docs/`（首次启动自动播种示例文件）。

本地构建 APK 需要 Android NDK + SDK + Java 17：

```sh
# 1) 下载 SDL2 源码（作为子项目参与每个 ABI 的构建）
curl -fLo .cache/android/SDL2.tar.gz https://github.com/libsdl-org/SDL/releases/download/release-2.32.10/SDL2-2.32.10.tar.gz
tar xzf .cache/android/SDL2.tar.gz -C .cache/android/

# 2) 生成 APK（默认 arm64-v8a；-PRE_ABIS=x86_64 可加模拟器架构）
cd android
../.cache/android/gradle-8.9/bin/gradle :app:assembleDebug --no-daemon
# 产物: app/build/outputs/apk/debug/app-debug.apk
```

Linux 需先安装依赖：

```sh
sudo apt-get install -y cmake ninja-build libx11-dev libgl1-mesa-dev libxcursor-dev libxinerama-dev libxi-dev
```

macOS 打通用二进制：

```sh
cmake -S . -B build -G Ninja -DCMAKE_OSX_ARCHITECTURES="x86_64;arm64"
```

## 安装包与右键菜单

发布版由 GitHub Actions 自动构建。手动打包脚本位于 `packaging/`：

| 平台 | 格式 | 脚本 | 架构策略 | 右键菜单 |
| --- | --- | --- | --- | --- |
| Windows | NSIS `.exe`（MUI2 标准安装向导） | `packaging/windows/build_installer.bat` | `windows-universal` 一个包内含 x64 + ARM64 两份二进制；安装时用 `IsNativeARM64` / `RunningX64` 自动选 | `HKCR\*` + `HKCR\SystemFileAssociations\.ext`（89 种常用文本/代码类型）+「打开方式」注册：「用 RapidEditor 打开」 |
| macOS | `.pkg` | `packaging/macos/build_pkg.sh` | 一份 `x86_64;arm64` 通用二进制，Intel / Apple Silicon 通用 | Finder 右键「打开方式 → RapidEditor」+「快速操作 / 用 RapidEditor 打开」 |
| Linux | `.AppImage` | `packaging/linux/build_appimage.sh` | 分别产出 `x86_64` / `aarch64` 两个包，`install-linux.sh` 按 `uname -m` 自动选 | `.desktop` MimeType 关联「打开方式」+ `file-manager/actions` 右键动作 |

三个平台都**不会修改用户默认的打开程序**；右键菜单只在选中文件时传入路径，主程序通过命令行参数（Windows/Linux）或 Apple Event 队列（macOS）打开新标签页。中文路径同样可用。

各目录的 README 有完整说明：[Windows](packaging/windows/README.md) · [macOS](packaging/macos/README.md) · [Linux](packaging/linux/README.md)。

### 下载后怎么装

- **Windows**：运行 `...-windows-universal-setup.exe`（推荐），或按机器选 `x64` / `arm64` 包。
- **macOS**：打开 `...-macos-universal.pkg`。未签名，首次请右键 →「打开」（详见 macOS README）。
- **Linux**：下载 `install-linux.sh` 后 `chmod +x && ./install-linux.sh`；脚本会识别架构并自动取对应 AppImage。也可以直接运行对应架构的 AppImage。

## 自动发布

`.github/workflows/release.yml`：

| 触发 | 行为 |
| --- | --- |
| 推送 `v*` 标签 | 三平台并行编译 → 上传 artifact → 创建 GitHub Release 附上全部安装包 |
| push / PR 到 main | 只编译并上传 artifact，不发 Release |
| 手动触发 | 可指定版本号、勾选是否发布 |

```sh
git tag v1.1.3 && git push origin v1.1.3
```

Job 说明：

- `windows`：`windows-latest` 上用 llvm-mingw 一次拿到 x64 与 ARM64 两份二进制（不依赖 Visual Studio），产出 3 个 NSIS 安装包；ARM64 编译失败时降级为仅 x64 包，不阻断发布。同时跑 **OCR E2E**（真实引擎 + bundled 布局发现）、**129 个单测**，并把 x64 安装包静默安装后校验 OCR 载荷完整路径。
- `macos`：`macos-15` 上一次编译 universal 二进制，`pkgbuild` 制作 `.pkg`，内含 Quick Action；打包后跑 OCR E2E。
- `linux`：`ubuntu-24.04`（x86_64）与 `ubuntu-24.04-arm`（aarch64）各产一个 AppImage；打包后跑 OCR E2E。
- `android`：Android APK（arm64 / x86_64）。
- `payload-check`：解包 macOS pkg 与两个 Linux AppImage，按**完整路径**断言 OCR 库与三个模型（`scripts/verify_release_payload.py`）。「文件在包里」不等于「运行时能找到」——v1.3.14 就是库和模型都在但放错目录，CI 全绿而 OCR 实际失效。
- `release`：`needs: [meta, windows, macos, linux, android, payload-check]`，合并 artifact、附加 `install-linux.sh`、创建 Release。任一前置失败即阻断发布。

## 目录结构

```
src/rapideditor.c         主程序（UI 与编排；模型层拆为 200+ 个 np_*.c 模块）
src/np_*.c / np_*.h        模型层：AI 底座 / 补丁 / 上下文 / 逆向 / 文档格式 / 检索
                           （纯 C99、无 CUI 依赖，可独立单测）
vendor/CUI/                CUI UI 库（含 CJK 光标 / 大文件 / macOS 打开方式补丁）
vendor/rapidocrlite/       本地 OCR 引擎（C ABI 头 + 四平台动态库）
models/ocr/                PP-OCRv6 det / rec 模型与字典
assets/                     PNG / ICO / ICNS 图标（packaging/make_icons.py 生成）
scripts/                   129 个单测 + 4 个 E2E + 门禁脚本 + 产物校验器
packaging/windows/         NSIS 安装包、交叉工具链、右键菜单
packaging/macos/           pkg 打包、Info.plist、Quick Action、postinstall
packaging/linux/           AppImage、AppRun、.desktop、安装/卸载脚本
.github/workflows/         自动编译发布
docs/NOTES.md              vendored CUI 补丁说明
docs/QUALITY.md            测试与质量门禁（三层防线 + 一键门禁 + 排障陷阱）
docs/ROADMAP.md            架构收敛路线图（AI 原生化改造的分批计划与验收标准）
```

## 许可

本项目 MIT，见 [LICENSE](LICENSE)。vendored CUI 遵循其原始许可，见 `vendor/CUI/LICENSE` 与 `vendor/CUI/THIRD_PARTY.md`。
