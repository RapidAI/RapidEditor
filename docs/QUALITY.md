# 测试与质量门禁

本文说明仓库的多层质量防线、一键门禁入口，以及各层已知的方法论陷阱（均来自实际
排障，写在注释里容易丢，集中记录在此）。

## 发版前预检（强制）

```powershell
powershell -ExecutionPolicy Bypass -File scripts\preflight_release.ps1
```

v1.3.13 连删三次 tag 的根因不是发版 commit：调用点已提交、配套声明留在未提交的
工作树，本地增量构建察觉不到缺口。**推 tag 前必须跑上面的预检**：它把 `HEAD`
用 `git archive` 导出到临时目录，在干净树上跑预处理结构校验 + OCR 载荷完整性 +
configure + 全量构建 + 单测 + E2E，任何一个阶段失败都直接拒绝打 tag。
`-Quick` 跳过 E2E（离线 / 无 pandoc 时用），`-Ref v1.3.13` 可验证已有 tag。

预处理结构校验拦 `#else after #else` 这类只在非 Windows 平台暴露的编译错误；OCR
载荷完整性拦「库/模型未入库」——三个平台的打包脚本在 OCR 文件缺失时会静默跳过，
CI 照样绿但安装包没有本地 OCR，v1.3.14 安装后核验发现过这个风险（当次载荷齐全）。

**载荷「有文件」还不等于「放对位置」**：v1.3.14 的 macOS/Linux 包都含 OCR 库和
三个模型，但 `cp -R models/ocr <dest>/` 把它们放成了 `<dest>/ocr/`，而
`np_ocr_open_bundled` 找的是 `<exe_dir>/models/ocr/`，OCR 实际不可用（CI 全绿）。
现在两个打包脚本改为复制 `models` 父目录，并在复制后逐个断言目标模型路径存在，
缺一个就构建失败。核验已发布包的正确姿势是解包后看**完整路径**，不是搜文件名：
macOS pkg 的 Payload 是 gzip + 老式 ASCII cpio，Linux AppImage 是 zstd squashfs
（元数据块即使未置 0x8000 标志也可能是 zstd）。Windows NSIS 布局一直是
`$INSTDIR\models\ocr\`，是正确的。

这套解包核验已沉淀为 `scripts/verify_release_payload.py`。release workflow 里
`payload-check` job 在**每次构建**都解包 macOS pkg / 两个 Linux AppImage（venv
安装 `zstandard`），按完整路径断言 OCR 库和三个模型，并额外要求 `models/` 父目录
存在；`release` job 依赖它，失败即阻断发布。Windows 则在自己的构建 job 里把
x64 NSIS 安装包**静默安装**到临时目录后用 `--installed` 断言同样几项完整路径
（`make_installers.bat` 对 OCR 文件也是 `if exist` 守卫，漏了照样能构建成功）。
失败时输出 `::error::` annotation。本地用法：
`python3 scripts/verify_release_payload.py dist/`，或单验安装树
`python3 scripts/verify_release_payload.py <任一目录> --installed <安装目录>`
（后者不会为 dist 里缺失的 pkg/AppImage 误报）。

**OCR E2E 进 CI**：release workflow 的 windows job 在 x64 构建后跑
`run_e2e.ps1 -OnlyOcr`（真实引擎 + 模型 + 上述 bundled 布局用例）；`-OnlyOcr`
只编译运行 `e2e_ocr`，跳过需要 mock 服务器的 x3 和需要 pandoc 的 dcv——那两个
仍只在本地完整预检里跑。这样每次提交（不只发版）都能验证运行时布局发现。

**OCR E2E 四平台同源**：`scripts/e2e_ocr.c` 把路径分隔符、文件探测、临时目录清理、
库拷贝和仓库根查找抽成条件编译层（Win32 / POSIX），测试逻辑四平台共用一份；
`scripts/run_e2e_ocr.sh` 用本机 `cc` 编译 harness + `np_ocr.c`（Linux 链 `-ldl`），
release workflow 的 macOS 与 Linux job 在打包后各跑一次。此前 macOS/Linux 只有
**静态**产物校验，`.dylib`/`.so` 的 `dlopen`、依赖解析与真实识别从未在对应平台
验证过；现在任一平台加载失败都会让该 job 失败，并因 `payload-check`/`release`
依赖关系阻断发布。编译需注意：POSIX 侧用 `-std=gnu99`（strict c99 下 glibc 隐藏
`lstat`/`getcwd`/`readlink` 原型）；Windows 侧不要用无声明的 `getcwd`（MSVC 隐式
int 会截断指针），继续用 `GetCurrentDirectoryA`。

**macOS runner 自带 bash 3.2**：`set -u` 下 `"${empty_array[@]}"` 会直接
`unbound variable`，脚本在编译前就退出，而 GitHub 日志正文需要 admin 才能下载。
定位手法是让 workflow 把失败行写成 `::error::` annotation（匿名可读）；修复是
把平台链接参数作为函数位置参数传入，不展开空数组。首次接入就是这样抓到
macOS 步骤在脚本第 31 行退出，而不是误判成 dylib 加载失败。

**129 个单测进 CI**：windows job 紧接 E2E 后跑 `run_tests.ps1`（覆盖 AI、逆向、
文档转换、X3、MCP 等非 OCR 模块，外加 `check_config.py` 静态一致性检查）。此前单测
只在本地预检里跑，任何让单测回归的提交 CI 仍全绿；现在单测失败会让 windows job
失败，而 windows 是 `payload-check` 与 `release` 的前置依赖，因此自动阻断发布。
harness 自带 MSVC/SDK 探测，CI 上只需 runner 的 python 跑 `check_config.py`。

**接入即抓到的隐藏前置条件**：首次在 CI 跑，`test_agent` 与 `test_t8audit` 两个
roundtrip 用例失败，本地却全绿。根因是二者把文件写到 `build-msvc/`，注释声称
「目录存在」——那只是本地工作树的残留构建目录，CI 干净 checkout 里构建目录叫
`build-win-x64`，`np_ag_save`/`np_t8_save` 用 `fopen("wb")` 不建父目录，直接 `ERR_IO`。
修复是测试自己 `MKDIR`（存在也无害），与 `test_c4timeline` 的既有模式一致；判别力
用「本地移走 build-msvc 后重跑」验证过（当时 81 套件全过）。教训：**runIn=repo 的持久化
测试不能假设任何本地构建目录存在**。`run_tests.ps1` 的 `TEST FAILED` 现在也带用例名，
否则 CI 上只有裸失败行无法定位。CI 失败诊断见 workflow：先把 CAUSE annotation 输出
再打日志尾，因为 GitHub 每个 check 只显示约 10 条 annotation。

**产物路径校验不能只靠外部脚本**：应用真正调用的是 `np_ocr_open_bundled()`，
它从 exe 目录向上最多 4 层找 `<dir>/models/ocr/`。`scripts/e2e_ocr.c` 除显式
路径用例外，还在临时目录分别搭「正确布局（models/ocr + 库同目录）」与
「v1.3.14 错误布局（ocr/，无 models 父目录）」，驱动 bundled 发现：正确布局
必须能打开并识别 fixture，错误布局必须 fail-closed 返回 NULL，另外验证开发树
向上查找。把查找路径改坏会让这两个正向用例失败，确认用例有判别力。

CI 侧 release workflow 在 Windows / macOS / Linux / Android 各平台构建步骤失败时
会把错误行写成 Actions annotations（`::error::`），匿名读 `/check-runs/{id}/annotations`
即可拿到编译错误，不必再临时改 workflow。

## 总览

| 层 | 入口 | 检测什么 | 典型战果 |
|---|---|---|---|
| 功能回归 | `scripts/run_tests.ps1` | 129 个独立构建的单元套件（每套件数十至上百断言） | X3 终态语义误标、pandoc 3.x 格式名 |
| 动态堆检查 | 同上 `-HardHeap` / `-PageHeap` | 越界写、野 free、双重释放（运行时触发才报） | `np_net_request_win` buf 未初始化 |
| 静态路径分析 | `cl /analyze`（手工，见下） | 「条件恰好走到边界才触发」的无感缺陷 | `sem_answer` 1 字节越界、预览服务器无上界 fread |
| 进程级 E2E | `scripts/run_e2e.ps1` | 真实 WinHTTP / 真实 spawn pandoc 的端到端行为 | mock 401/429/5xx→状态映射、密钥 scrub |
| 跨平台 OCR E2E | `scripts/run_e2e_ocr.sh` / `run_e2e.ps1 -OnlyOcr` | 四平台真实 `dlopen`/`LoadLibrary` + 模型识别 + bundled 布局发现 | v1.3.14 错误布局 fail-closed；POSIX 运行时依赖缺口 |
| 一键门禁 | `scripts/quality_gate.ps1` | 构建 + 回归 + E2E 串联，任一失败非零退出 | — |

## 一键门禁

```powershell
powershell -ExecutionPolicy Bypass -File scripts\quality_gate.ps1 [-HardHeap]
```

三阶段：ninja 构建（自动发现 MSVC/SDK 环境）→ 129 套件回归 → 进程级 E2E。
任一阶段失败即退出非零；`-HardHeap` 透传给两个 runner。

## 单元回归 run_tests.ps1

每个套件用 MSVC `cl /W4` 独立构建（测试自 stub 网络层），exe 与中间产物全部落在
`%TEMP%\rapideditor-tests`，仓库不污染。少数套件（fixture 依赖仓库相对路径）以
`runIn = "repo"` 在仓库根 CWD 运行——这些套件产生的临时文件须自行清理，`.gitignore`
里的 `*.tmp` / `.s1test_root/` 是后备防线。

- `-HardHeap`：调试 CRT（`/MDd`）+ 强制包含堆守卫头（`.CRT$XCU` 初始化器在 main 前
  打开 `_CRTDBG_CHECK_ALWAYS_DF`），**每次分配/释放都校验整个堆**。无需管理员。
- `-PageHeap`：gflags full PageHeap，逐套件启用/运行/禁用。**需要管理员**（写注册表），
  无提权环境下脚本自动降级并告警。

**陷阱（重要）**：堆守卫头里**不要加 `_CRTDBG_DELAY_FREE_MEM_DF`**。延迟释放使堆单调
增长，而 `CHECK_ALWAYS_DF` 每次操作都遍历全堆——分配密集的套件呈 O(n²)：实测
test_f5ooxml 跑 11 分钟、内存 1.2 GB 未见顶；去掉后全量仅约 90 秒。

**注意**：`-HardHeap` 是「全堆校验」，抓的是**已被触发**的破坏；对只在特定分配布局下
才爆的 bug（如栈上未初始化指针恰好指向合法堆块）仍可能漏过，所以它不能替代
PageHeap 或静态分析，三者互补。

## 进程级 E2E run_e2e.ps1

- `e2e_x3.c`：九场景走真实 WinHTTP 栈，打到 `scripts/mock_x3.py`（127.0.0.1:8765）。
  scrub-key 场景断言密钥来自环境变量 `X3_E2E_KEY=sk-live-abc123`——新 shell 未设置时
  该场景退化为「缺凭据」，表象像语义回归，实为环境缺失（runner 会自动注入）。
- `e2e_dcv_pandoc.c`：真实 spawn pandoc 三场景。pandoc 定位顺序：
  `PANDOC_EXE` 环境变量 → PATH 搜索 → 用户目录兜底；未安装时优雅 SKIP（exit 0）。
- mock 服务器由 runner 启动/停止（按端口 8765 清理），产物全在临时目录。
- **真实公网模式**：设 `X3_E2E_BASE` 指向真实 provider（可带查询后缀，
  如 `https://x3-skillhub.app.workbuddy.host/?sharecode=...`）即对真实
  HTTPS 端点跑同一组场景；allowlist host 从 base 提取，真实网络下套件
  超时自动放宽到 20s。第 10 个场景 `install`（搜索→下载→解包→验装→
  篡改拒绝）覆盖 np_skillmgr 安装闭环。

## 静态分析（手工运行）

```powershell
cl /nologo /utf-8 /W4 /analyze /wd28301 /c src\<file>.c
```

- `/wd28301` 抑制 SDK 头的 intrinsic 注解噪音；C6262（栈用量 16KB 阈值）对桌面程序
  一律误报，忽略。
- 价值集中在 C6001/C6011（未初始化）、C6386/C6385（越界）、C4701（局部变量）。
  **每条都要人工核实代码路径再修**——追加/扩容路径上的 memset、clamp 不变量、
  守卫变量都能构成误报证明。误报要有路径证明才放过，不要因为「读起来像误报」就放过。
- 已修缺陷与误报的完整清单见会话报告《MSVC静态审计报告》。

## 已知的排障陷阱（历史记录）

1. **CJK 路径 remove**：CRT ANSI `remove()` 按活动代码页解释 UTF-8 字节，删除的是
   另一个名字——真实文件残留且无报错。凡路径可能含 CJK，创建/删除必须配对使用
   `np_ai_write_context` / `np_ai_remove`（或同类宽字符封装）。
2. **ninja 直调 cl.exe**：不会跑 vcvars，需要 INCLUDE/LIB/PATH 环境变量；
   `quality_gate.ps1` / `run_e2e.ps1` 内置了「最新 edition/toolset + SDK」自动发现，
   不要假设裸 `ninja` 可用。
3. **gflags 写注册表需管理员**：无提权环境用 `-HardHeap` 方案替代，不要反复尝试提权。
4. **Windows Kits Debuggers 路径**：gflags/cdb 在
   `C:\Program Files (x86)\Windows Kits\10\Debuggers\x64\`，不在 PATH 上。
