cmake_minimum_required(VERSION 3.16)

# On Apple, OBJCXX must be declared together with the project() call: enabling
# it later via enable_language() breaks on CMake >= 3.30 runners with
# "required internal CMake variable not set: CMAKE_OBJCXX_COMPILE_OBJECT".
if(APPLE)
    project(RapidEditor
        VERSION 1.3.16
        DESCRIPTION "A fast multi-tab notepad and source-code editor built on CUI"
        HOMEPAGE_URL "https://github.com/RapidAI/RapidEditor"
        LANGUAGES C CXX OBJCXX)
else()
    project(RapidEditor
        VERSION 1.3.16
        DESCRIPTION "A fast multi-tab notepad and source-code editor built on CUI"
        HOMEPAGE_URL "https://github.com/RapidAI/RapidEditor"
        LANGUAGES C CXX)
endif()

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Sources contain UTF-8 Chinese string literals. MSVC otherwise assumes the
# active code page (GBK on zh-CN) and mangles them, breaking string literals.
if(MSVC)
    add_compile_options(/utf-8)
endif()

# ---------------------------------------------------------------------------
# Vendored UI library (https://github.com/yappologistic/CUI).
# The vendored copy carries local patches: CJK caret advance fixes, large-file
# (100 MB+) editing support, and macOS "Open With" Apple Event support.
# See docs/NOTES.md in this repository.
# ---------------------------------------------------------------------------
set(CUI_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(CUI_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
set(CUI_PLATFORM       "auto" CACHE STRING "CUI window backend (auto/win32/cocoa/x11)")
# PNG decoding is needed to show the LaTeX preview (xelatex -> PDF -> pdftoppm PNG).
set(CUI_STB_IMAGE      ON  CACHE BOOL "" FORCE)
# OpenType shaping (the editor's experimental ligature switch runs on it).
set(CUI_TEXT_SHAPING   ON  CACHE BOOL "" FORCE)

# Android: build SDL2 as a subproject (RE_SDL2_SOURCE points at an SDL2
# source tree) so every ANDROID_ABI gets a matching libSDL2, and CUI's
# sdl2 backend links it without find_package. Desktop builds keep using
# the system SDL2 via CUI's find_package.
if(ANDROID)
    if(EXISTS "${RE_SDL2_SOURCE}")
        add_subdirectory("${RE_SDL2_SOURCE}" sdl2-build EXCLUDE_FROM_ALL)
    else()
        message(FATAL_ERROR "Android build needs RE_SDL2_SOURCE pointing at an SDL2 source tree (got '${RE_SDL2_SOURCE}')")
    endif()
endif()

add_subdirectory(vendor/CUI)

# ---------------------------------------------------------------------------
# RapidEditor executable
# ---------------------------------------------------------------------------
find_package(Threads REQUIRED)

set(RE_SOURCES src/rapideditor.c src/np_preview.c src/np_font_bundle.c
               src/np_updater.c src/np_latex_templates.c src/np_zip.c
               src/np_net.c src/np_json.c src/np_aiignore.c src/np_agent_loop.c src/np_tinytex.c src/np_templates_online.c
               src/np_synctex.c src/np_bt.c src/np_bt_templates.c src/np_btgen.c src/np_texthex.c
               src/np_dc6.c src/np_dc7.c src/np_r7ext.c src/np_aitool.c
               # B4 诊断→修复闭环（多来源诊断聚合 + 修复候选，模型无 CUI，只读）
               src/np_b4diag.c
               # C2 本地 Agent 会话化（多轮消息 + 写门禁 + 变更回读，模型无 CUI，只读）
               src/np_agent.c
               # T8 审计、许可与回滚（版本链 + 许可分级 + 停用/回滚候选，模型无 CUI，只读）
               src/np_t8audit.c
               # B6 补全升级（多行 + tabstop + 链式接受提示 + 来源指示，模型无 CUI，只读）
               src/np_b6.c
               # C1 文档专属智能（MD 大纲改写 · Mermaid 校验 · HTML 元素定位 · LaTeX l.NN 日志，模型无 CUI，只读）
               src/np_c1doc.c
               # C3 智能动作包（JSON 规则包导入/导出 + track/文件类型/魔数元数据，模型无 CUI，只读）
               src/np_c3act.c
               # T9 自动更新与黄金样本回归联动（更新切换前进程内门禁 + 审计日志，无网络无 spawn）
               src/np_t9gate.c
               # C4 持久化 AI 时间线（revision+SHA-256 指纹并列记录、磁盘检查点、可搜索可回滚）
               src/np_c4timeline.c
               # D2 项目级 RAG 探索（本地内容级索引+检索，行级/偏移级双引用，只读无网络）
               src/np_rag.c
               # D3 协作评审（评审线程锚定 revision+指纹+行/字节双引用，可共享评审包）
               src/np_collab.c
               # D1 多模态上下文基础（图像头部元数据和来源打包，UI-free 纯 C99）
               src/np_multimodal.c
               # D1 视觉后端联调（注入式解码 → 8x8 亮度网格与候选视觉卡，UI-free 核心）
               src/np_mmv.c
               # D1 默认注入式后端（stb_image 静态实例：PNG/JPEG/BMP/GIF，WebP 降级）
               src/np_mmv_backend.c
               # D1 本地 OCR（RapidOCRLite C ABI 动态加载 + 打包 PP-OCRv6 模型）
               src/np_ocr.c
               # D4 自适应布局数据层（断点/面板预算/比例裁决，UI-free 纯 C99）
               src/np_layout.c
               # X3 Skill/MCP 搜索源路由补齐（注入式 transport，缺口→查询→多源→命中）
               src/np_skillsearch.c
               # X3 真实搜索 API 适配层（HTTP 状态/凭据/响应体门禁，transport 仍注入）
               src/np_x3api.c
               # X3 搜索源配置检查清单（只读同源/凭据/范围检查，BLOCK/WARN/PASS）
               src/np_x3check.c
               # F5 格式路径语法与证据回跳（三种语法→字节区间→B5 Citation→本地回读）
               src/np_f5path.c
               # F2→F5 端到端证据回跳联调（解包部件到内存 + 节点白名单 + 偏移交叉校验）
               src/np_f5ooxml.c
               # 文档转换桥接（pandoc/LibreOffice headless 可选，argv 化注入式进程，降级到内置解析）
               src/np_docconv.c
               # docconv 后端自动探测（注入式 exists/PATH，只发现不执行，降级提示）
               src/np_dcvprobe.c
               src/np_latex_table.c src/np_latex_tidy.c src/np_font_scan.c
               src/np_ai.c src/np_qr.c src/np_maclaw.c src/np_openai.c
               src/np_latex_html.c
               # S0 AI-native底座：三轨任务/补丁/上下文 + 二进制守卫 + AI能力层 + 工具链
               src/np_job.c src/np_patch.c src/np_bytepatch.c src/np_hexundo.c src/np_integrity.c
               src/np_filesafety.c src/np_capability.c src/np_toolchain.c
               src/np_context.c src/np_citation.c
               # S1 工作流：探测路由 + 工具链自动供给 + Skill/MCP 管理 + 原生文本工具
               src/np_probe.c src/np_sandbox.c src/np_toolinstall.c src/np_toolinstall_zip.c
               src/np_skillmgr.c src/np_texttools.c
               src/np_sqlite.c src/np_review.c src/np_review_panel.c
               # M4 B2计划卡 + F3 schema 树汇合（模型无 CUI，UI 独立文件）
               src/np_plancard.c src/np_plancard_ui.c
               # M3 B1 Composer → Job → PatchSet（模型无 CUI，UI 独立文件）
               src/np_composer.c src/np_composer_ui.c
               # F2 OOXML(OPC) 容器解析与结构树（模型无 CUI，UI 独立文件）
               src/np_ooxml.c src/np_ooxml_ui.c
               # H3/H4 字节解释 + 结构化字节搜索（模型无 CUI）
               src/np_byteintel.c src/np_disasm.c src/np_deq.c
               src/np_featcard.c
               src/np_sqlquery.c
               src/np_cfg.c
               src/np_revasst.c
               src/np_patchimpact.c
               src/np_binsummary.c
               # DC1 本地反编译后端桥接（内置启发式 + 注入外部后端，只读）
               src/np_decomp.c
               # DC2 AI 函数级高级源码生成（内置签名模板 + 注入 AI 后端，只读）
               src/np_dc2.c
               # DC3 类型与函数签名推断（文本启发式 + 证据/置信度，只读，不写符号表）
               src/np_dc3.c
               # DC4 控制流高级结构还原（CFG 模式识别 + 回跳锚点，只读）
               src/np_dc4.c
               # DC5 V0–V3 分级等价验证门面（复用 np_deq，fail-closed，只读）
               src/np_dc5.c
               # DC8 候选源码审查与生命周期（只读审查会话，写回必须 Patch Job）
               src/np_dc8.c
               # H7 字节 Diff Review（模型无 CUI）
               src/np_bytediff.c
               # X9 SearchProfile 可配置知识搜索接口（模型无 CUI）
               src/np_searchprofile.c src/np_searchhit.c
               # X6 MCP 工具服务器：动态发现/健康检查/不可信输出清洗（模型无 CUI，传输注入）
               src/np_mcp.c
               # 批次 6：MCP 工具 → registry / agent loop 的 fail-closed 接线层
               src/np_mcp_runtime.c
               # 批次 7：Skill → registry / agent loop（仅加载 SKILL.md，不执行入口命令）
               src/np_skill_runtime.c
               # X10 混合知识索引与 Context Pack（自研 BM25 + 注入式向量）
               src/np_kbidx.c)

# Detect WebKitGTK early on Linux so we pick the right source and link libs.
set(RE_HAVE_WEBKITGTK OFF)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(WEBKITGTK QUIET webkit2gtk-4.1)
        if(WEBKITGTK_FOUND)
            set(RE_HAVE_WEBKITGTK ON)
        endif()
    endif()
endif()

# Native embedded WebView backend (one per platform, same np_webview.h API).
if(WIN32)
    # WebView2 C++ COM bridge; dynamically loads WebView2Loader.dll (Evergreen).
    list(APPEND RE_SOURCES src/np_webview2_bridge.cpp)
elseif(APPLE)
    # WKWebView (WebKit.framework, part of macOS).
    list(APPEND RE_SOURCES src/np_webview_cocoa.mm)
elseif(ANDROID)
    # Android WebView (part of the OS) driven from Java over JNI; the C side
    # implements the same np_webview.h API as the other backends.
    list(APPEND RE_SOURCES src/np_webview_android.c)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    if(RE_HAVE_WEBKITGTK)
        list(APPEND RE_SOURCES src/np_webview_gtk.cpp)
    else()
        # No WebKitGTK: HTML preview falls back to the system browser.
        list(APPEND RE_SOURCES src/np_webview_stub.cpp)
        message(STATUS "WebKitGTK not found: HTML preview uses system-browser fallback")
    endif()
endif()

if(ANDROID)
    # Android (pad, DeX/PC-mode): the editor builds as a shared library that
    # SDL2's Java activity loads. `main` is renamed to SDL_main, which
    # SDLActivity resolves on a dedicated native thread.
    add_library(RapidEditor SHARED ${RE_SOURCES})
    target_link_libraries(RapidEditor PRIVATE cui::cui Threads::Threads)
    target_compile_definitions(RapidEditor PRIVATE main=SDL_main)
    # liblog: __android_log_print diagnostics from np_android_bootstrap/main.
    target_link_libraries(RapidEditor PRIVATE log)
else()
    add_executable(RapidEditor ${RE_SOURCES})
    target_link_libraries(RapidEditor PRIVATE cui::cui Threads::Threads)

    # Set WIN32_EXECUTABLE / dead-strip / LTO flags and the GUI subsystem entry point.
    cui_app_target(RapidEditor)
endif()

# D1 本地 OCR: RapidOCRLite C ABI header is needed wherever the backend is
# compiled in (np_ocr.c includes it only when !__ANDROID__); the shared lib
# itself is resolved at runtime via dlopen/LoadLibrary, no link-time dep.
if(NOT ANDROID)
    target_include_directories(RapidEditor PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/vendor/rapidocrlite/include")
endif()

if(WIN32)
    # WebView2 C++ headers (loader functions are resolved via LoadLibrary, so
    # no import .lib is needed).
    target_include_directories(RapidEditor PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/vendor/webview2/include")

    # CommandLineToArgvW / LocalFree for UTF-8 command lines; ws2_32 for the
    # built-in loopback HTTP server used by the HTML Web preview; crypt32 for
    # DPAPI-encrypted LLM API keys in config.ini.
    target_link_libraries(RapidEditor PRIVATE shell32 ws2_32 winhttp crypt32)

    # Copy the architecture-matching WebView2Loader.dll next to the exe so the
    # runtime loader can find it. Detect the target CPU from the toolchain or
    # the MSVC -A platform, with CMAKE_SIZEOF_VOID_P / PROCESSOR as fallbacks.
    # RE_TARGET_ARCH can be forced by CI (MSVC + Ninja cross-compile has no
    # CMAKE_GENERATOR_PLATFORM and reports the host processor).
    string(TOLOWER "${RE_TARGET_ARCH}" RE_FORCE_ARCH)
    string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" RE_PROC_LOWER)
    if(RE_FORCE_ARCH MATCHES "arm64|aarch64")
        set(RE_WV2_ARCH arm64)
    elseif(RE_FORCE_ARCH MATCHES "x64|amd64|x86_64")
        set(RE_WV2_ARCH x64)
    elseif(RE_PROC_LOWER MATCHES "arm64|aarch64")
        set(RE_WV2_ARCH arm64)
    elseif(CMAKE_GENERATOR_PLATFORM STREQUAL "ARM64")
        set(RE_WV2_ARCH arm64)
    elseif(CMAKE_SIZEOF_VOID_P EQUAL 8)
        set(RE_WV2_ARCH x64)
    else()
        set(RE_WV2_ARCH x86)
    endif()
    set(RE_WV2_DLL "${CMAKE_CURRENT_SOURCE_DIR}/vendor/webview2/${RE_WV2_ARCH}/WebView2Loader.dll")
    if(EXISTS "${RE_WV2_DLL}")
        add_custom_command(TARGET RapidEditor POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${RE_WV2_DLL}" "$<TARGET_FILE_DIR:RapidEditor>/WebView2Loader.dll"
            COMMENT "Copying WebView2Loader.dll (${RE_WV2_ARCH}) next to RapidEditor.exe")
        message(STATUS "WebView2 loader: ${RE_WV2_ARCH} (${RE_WV2_DLL})")
    else()
        message(WARNING "WebView2Loader.dll not found at ${RE_WV2_DLL}")
    endif()

    # Embed the app icon + version info as a native Windows resource so the
    # title bar / taskbar show the icon without shipping a separate file.
    set(RE_RC_OUT "${CMAKE_CURRENT_BINARY_DIR}/rapideditor.rc")
    # windres mis-parses include paths containing spaces, and cui::cui would
    # propagate such a path to every source. Compile the resource in its own
    # object library with no linked dependencies, then link it into the app.
    file(TO_CMAKE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/assets/rapideditor.ico" RE_ICON_ABS)
    configure_file(src/rapideditor.rc.in "${RE_RC_OUT}" @ONLY)
    enable_language(RC)
    add_library(re_res OBJECT "${RE_RC_OUT}")
    set_source_files_properties("${RE_RC_OUT}" PROPERTIES INCLUDE_DIRECTORIES "")
    target_link_libraries(RapidEditor PRIVATE re_res)

elseif(APPLE)
    # OBJCXX language is enabled by the conditional project() call at the top
    # (WKWebView: Objective-C++ source).
    find_library(COCOA_LIBRARY Cocoa REQUIRED)
    find_library(WEBKIT_LIBRARY WebKit REQUIRED)
    target_link_libraries(RapidEditor PRIVATE ${COCOA_LIBRARY} ${WEBKIT_LIBRARY})

elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # np_ocr.c calls dlopen() on POSIX for the runtime-loaded OCR engine.
    target_link_libraries(RapidEditor PRIVATE ${CMAKE_DL_LIBS})
    if(RE_HAVE_WEBKITGTK)
        target_include_directories(RapidEditor PRIVATE ${WEBKITGTK_INCLUDE_DIRS})
        target_link_libraries(RapidEditor PRIVATE ${WEBKITGTK_LIBRARIES})
        target_compile_options(RapidEditor PRIVATE ${WEBKITGTK_CFLAGS_OTHER})
        target_link_options(RapidEditor PRIVATE ${WEBKITGTK_LDFLAGS_OTHER})
        message(STATUS "WebKitGTK found: HTML preview uses embedded WebKitGTK")
    endif()
endif()

# D1 本地 OCR（可选依赖，全平台）：把对应平台的 RapidOCRLite 动态库与打包
# PP-OCRv6 模型拷到 exe 旁，np_ocr_open_bundled 运行时按同名查找。四个平台
# 共用一份 C ABI 头（追加字段经 struct_size 兼容），只有库文件名/目录不同。
# 缺件只是降级（np_ocr fail-closed），不阻断构建。
if(WIN32)
    set(RE_OCR_LIB "${CMAKE_CURRENT_SOURCE_DIR}/vendor/rapidocrlite/x64/rapidocrlite.dll")
    set(RE_OCR_LIB_OUT "rapidocrlite.dll")
elseif(APPLE)
    if(CMAKE_OSX_ARCHITECTURES MATCHES "arm64" AND NOT CMAKE_OSX_ARCHITECTURES MATCHES "x86_64")
        set(RE_OCR_LIB "${CMAKE_CURRENT_SOURCE_DIR}/vendor/rapidocrlite/macos_arm64/librapidocrlite.5.0.0.dylib")
    else()
        set(RE_OCR_LIB "${CMAKE_CURRENT_SOURCE_DIR}/vendor/rapidocrlite/macos_x86_64/librapidocrlite.5.0.0.dylib")
    endif()
    set(RE_OCR_LIB_OUT "librapidocrlite.5.0.0.dylib")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT ANDROID)
    # Android uses bionic libc and cannot load the glibc-linked .so; its
    # np_ocr build stays fail-closed (see the __ANDROID__ guard below).
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
        set(RE_OCR_LIB "${CMAKE_CURRENT_SOURCE_DIR}/vendor/rapidocrlite/linux_aarch64/librapidocrlite.so.5.0.0")
    else()
        set(RE_OCR_LIB "${CMAKE_CURRENT_SOURCE_DIR}/vendor/rapidocrlite/linux_x86_64/librapidocrlite.so.5.0.0")
    endif()
    set(RE_OCR_LIB_OUT "librapidocrlite.so.5.0.0")
endif()

if(RE_OCR_LIB AND EXISTS "${RE_OCR_LIB}")
    add_custom_command(TARGET RapidEditor POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${RE_OCR_LIB}" "$<TARGET_FILE_DIR:RapidEditor>/${RE_OCR_LIB_OUT}"
        COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${CMAKE_CURRENT_SOURCE_DIR}/models/ocr"
                "$<TARGET_FILE_DIR:RapidEditor>/models/ocr"
        COMMENT "Copying ${RE_OCR_LIB_OUT} + models/ocr next to RapidEditor")
    message(STATUS "Local OCR runtime: ${RE_OCR_LIB}")
else()
    message(STATUS "Local OCR runtime not found for this platform; OCR disabled (optional)")
endif()

set_target_properties(RapidEditor PROPERTIES OUTPUT_NAME "RapidEditor")

install(TARGETS RapidEditor RUNTIME DESTINATION bin LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR} ARCHIVE DESTINATION bin)

if(ANDROID)
    set(RE_BACKEND sdl2)
elseif(WIN32)
    # Ship the matching loader alongside the exe in install/dist payloads.
    install(FILES "${RE_WV2_DLL}" DESTINATION bin)
    set(RE_BACKEND win32)
elseif(APPLE)
    set(RE_BACKEND cocoa)
else()
    set(RE_BACKEND x11)
endif()
message(STATUS "RapidEditor ${PROJECT_VERSION} | backend=${RE_BACKEND} | system=${CMAKE_SYSTEM_NAME} | arch=${CMAKE_SYSTEM_PROCESSOR}")
