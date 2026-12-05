# One-shot regression runner for RapidEditor's standalone unit tests.
# Builds each test with MSVC (cl) and runs it, printing a summary.
# Usage: powershell -ExecutionPolicy Bypass -File scripts\run_tests.ps1 [-PageHeap]
#
# Each entry lists the test program and the implementation sources it links
# against (the tests stub out the network transport themselves).
#
# -PageHeap: run every suite under gflags full PageHeap (needs admin).
# -HardHeap: no-admin fallback - build each suite with the debug CRT (/MDd)
# plus a forced-include heap guard that validates the whole heap on every
# alloc/free and delays frees. Catches overruns / wild frees the same class
# of bug as the np_net_request_win uninitialized-buf crash.
param([switch]$PageHeap, [switch]$HardHeap)

$ErrorActionPreference = "Stop"
$gflags = "C:\Program Files (x86)\Windows Kits\10\Debuggers\x64\gflags.exe"
$usePH = $PageHeap -and (Test-Path $gflags)
if ($PageHeap -and -not $usePH) { Write-Warning "gflags not found; running without PageHeap" }
$useHH = $HardHeap -and -not $usePH
function Enable-PH([string]$img) { if ($usePH) { & $gflags /p /enable $img /full | Out-Null } }
function Disable-PH([string]$img) { if ($usePH) { & $gflags /p /disable $img | Out-Null } }

$repo = Split-Path -Parent (Split-Path -Parent $PSCommandPath)
$vsRoot = "C:\Program Files\Microsoft Visual Studio"
$vsDir = $null
foreach ($ed in Get-ChildItem $vsRoot -Directory -ErrorAction SilentlyContinue) {
    foreach ($c in Get-ChildItem $ed.FullName -Directory -ErrorAction SilentlyContinue) {
        $msvc = "$($c.FullName)\VC\Tools\MSVC"
        if (Test-Path $msvc) {
            $latest = Get-ChildItem $msvc -Directory | Sort-Object Name | Select-Object -Last 1
            if ($latest) { $vsDir = $latest.FullName }
        }
    }
}
if (-not $vsDir) { Write-Error "MSVC toolset not found under $vsRoot" }
$sdk = "C:\Program Files (x86)\Windows Kits\10"
$sdkVer = Get-ChildItem "$sdk\Include" -Directory | Where-Object { $_.Name -like "10.*" } |
          Sort-Object Name | Select-Object -Last 1
if (-not $sdkVer) { Write-Error "Windows SDK not found under $sdk" }
$ver = $sdkVer.Name

$env:INCLUDE = "$vsDir\include;$sdk\Include\$ver\ucrt;$sdk\Include\$ver\shared;$sdk\Include\$ver\um"
$env:LIB = "$vsDir\lib\x64;$sdk\Lib\$ver\ucrt\x64;$sdk\Lib\$ver\um\x64"
$env:PATH = "$vsDir\bin\Hostx64\x64;$env:PATH"

# Per-run directory: repeated back-to-back runs used to collide on stale .obj
# files still held by the previous cl process (LNK1104 / C1083 Permission denied).
$out = Join-Path $env:TEMP ("rapideditor-tests-" + [guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Force $out | Out-Null
Push-Location $out

# Extract functions verbatim from src/rapideditor.c so the standalone tests
# always exercise the real implementation (impl files land in $out, found
# via the /I include path). A function ends at the first column-0 '}'.
# NOTE: keep the assembly explicit (string + [char]10) - interpolating the
# regex group plus `n inside one double-quoted string corrupted the tail.
$srcRaw = Get-Content (Join-Path $repo "src\rapideditor.c") -Raw
$utf8NoBom = New-Object System.Text.UTF8Encoding($false)
function Extract-Fn([string]$signature, [string]$implPath) {
    $pat = [regex]::Escape($signature) + "\s*\{(.*?)\r?\n\}"
    $m = [regex]::Match($srcRaw, $pat, [System.Text.RegularExpressions.RegexOptions]::Singleline)
    if (-not $m.Success) { throw "cannot extract function: $signature" }
    $impl = $signature + " {" + [char]10 + $m.Groups[1].Value + [char]10 + "}"
    [System.IO.File]::WriteAllText($implPath, $impl, $utf8NoBom)
}
Extract-Fn "static void np_ai_strip_code_fence(char *buf, size_t cap)" (Join-Path $out "np_ai_strip_code_fence.impl")
Extract-Fn "static char *np_inline_clean(char *buf)" (Join-Path $out "np_inline_clean.impl")
Extract-Fn "static bool np_match(const char *p, const char *q, size_t n, bool match_case)" (Join-Path $out "np_match.impl")
Extract-Fn "static bool np_word_char(unsigned char c)" (Join-Path $out "np_word_char.impl")
Extract-Fn "static bool np_hex_parse_bytes(const char *s, bool ascii, unsigned char *out, int cap, int *out_n)" (Join-Path $out "np_hex_parse_bytes.impl")
Extract-Fn "static size_t np_row_tab2sp(const char *row, char *out, int tab)" (Join-Path $out "np_row_tab2sp.impl")
Extract-Fn "static size_t np_row_sp2tab(const char *row, char *out, int tab)" (Join-Path $out "np_row_sp2tab.impl")
Extract-Fn "static bool np_word_edge(const char *text, size_t len, size_t i, size_t n, bool ww)" (Join-Path $out "np_word_edge.impl")

$fail = 0

# Hard-heap guard header (only compiled in when -HardHeap is set).
# .CRT$XCU initializer flips on debug-CRT aggressive heap checking before
# main() runs, so every suite gets it without touching test sources.
if ($useHH) {
    [System.IO.File]::WriteAllText((Join-Path $out "heapguard.h"), @'
#if defined(_DEBUG)
#include <crtdbg.h>
static int heapguard_init(void) {
    /* CHECK_ALWAYS_DF validates the whole heap on every alloc/free.
       NOTE: do NOT add _CRTDBG_DELAY_FREE_MEM_DF here - never freeing makes
       the heap grow monotonically and every check becomes O(heap size),
       which is quadratic on allocation-heavy suites (observed: test_f5ooxml
       at 1.2GB and still climbing after 11 minutes). */
    _CrtSetDbgFlag(_CRTDBG_ALLOC_MEM_DF | _CRTDBG_CHECK_ALWAYS_DF);
    return 0;
}
#pragma section(".CRT$XCU", read)
__declspec(allocate(".CRT$XCU")) static int (*heapguard_p)(void) = heapguard_init;
#endif
'@, $utf8NoBom)
}

# Static config-key consistency check (needs no compiler).
Write-Host "== check_config ==" -ForegroundColor Cyan
python (Join-Path $repo "scripts\check_config.py")
if ($LASTEXITCODE -ne 0) { Write-Host "CONFIG CHECK FAILED" -ForegroundColor Red; $fail++ }
else { Write-Host "PASSED" -ForegroundColor Green }

$tests = @(
    @{ name = "test_ocr";     src = "scripts\test_ocr.c";      link = @("src\np_ocr.c") },
    @{ name = "test_fence";   src = "scripts\test_fence.c";   link = @() },
    @{ name = "test_inline";  src = "scripts\test_inline.c";  link = @() },
    @{ name = "test_stream_tools"; src = "scripts\test_stream_tools.c"; link = @("src\np_openai.c","src\np_json.c") },
    @{ name = "test_openai_tools"; src = "scripts\test_openai_tools.c"; link = @("src\np_openai.c","src\np_json.c") },
    @{ name = "test_agent_loop";  src = "scripts\test_agent_loop.c";  link = @("src\np_agent_loop.c","src\np_openai.c","src\np_json.c") },
    @{ name = "test_json";     src = "scripts\test_json.c";     link = @("src\np_json.c") },
    @{ name = "test_aiignore"; src = "scripts\test_aiignore.c"; link = @("src\np_aiignore.c") },
    @{ name = "test_openai";  src = "scripts\test_openai.c";  link = @("src\np_openai.c", "src\np_json.c") },
    @{ name = "test_maclaw";  src = "scripts\test_maclaw.c";  link = @("src\np_maclaw.c", "src\np_openai.c", "src\np_json.c") },
    @{ name = "test_match";   src = "scripts\test_match.c";    link = @() },
    @{ name = "test_hexfind"; src = "scripts\test_hexfind.c";  link = @() },
    @{ name = "test_transform"; src = "scripts\test_transform.c"; link = @() },
    # shaper vs HarfBuzz reference (P4 #17); needs the repo root as cwd for assets/fonts
    @{ name = "test_lig"; src = "scripts\test_lig.c"; link = @("vendor\CUI\src\cui_shape.c");
       include = @("vendor\CUI\src"); runIn = "repo" },
    # S0 AI-native底座 (A1/A3/A2/B5/H1/H2/H8/X1/X2/T1/T2/A4) - each test links only its modules
    @{ name = "test_s0_job";       src = "scripts\test_s0_job.c";       link = @("src\np_job.c") },
    @{ name = "test_s0_patch";     src = "scripts\test_s0_patch.c";     link = @("src\np_patch.c") },
    @{ name = "test_s0_binary";    src = "scripts\test_s0_binary.c";    link = @("src\np_bytepatch.c","src\np_integrity.c","src\np_filesafety.c") },
    @{ name = "test_s0_capability";src = "scripts\test_s0_capability.c";link = @("src\np_capability.c") },
    @{ name = "test_s0_toolchain"; src = "scripts\test_s0_toolchain.c"; link = @("src\np_toolchain.c") },
    @{ name = "test_s0_context";   src = "scripts\test_s0_context.c";   link = @("src\np_context.c","src\np_aiignore.c","src\np_citation.c","src\np_integrity.c","src\np_job.c") },
    @{ name = "test_s1_probe";     src = "scripts\test_s1_probe.c";     link = @("src\np_probe.c") },
    @{ name = "test_s1_toolinstall"; src = "scripts\test_s1_toolinstall.c"; link = @("src\np_toolinstall.c","src\np_toolinstall_zip.c","src\np_zip.c","vendor\CUI\src\cui_inflate.c","src\np_toolchain.c","src\np_integrity.c"); include = @("vendor\CUI\src","vendor\CUI\include"); runIn = "repo" },
    @{ name = "test_s1_skillmgr";  src = "scripts\test_s1_skillmgr.c";  link = @("src\np_skillmgr.c","src\np_texttools.c","src\np_capability.c","src\np_patch.c","src\np_job.c","src\np_integrity.c") },
    @{ name = "test_skill_runtime"; src = "scripts\test_skill_runtime.c"; link = @("src\np_skill_runtime.c","src\np_skillmgr.c","src\np_capability.c","src\np_agent_loop.c","src\np_openai.c","src\np_json.c","src\np_integrity.c"); runIn = "repo" },
    @{ name = "test_b10_late_modules"; src = "scripts\test_b10_late_modules.c"; link = @("src\np_tinytex.c","src\np_net.c","src\np_synctex.c","src\np_updater.c","src\np_templates_online.c","src\np_preview.c","src\np_integrity.c"); libs = @("winhttp.lib","shell32.lib") },
    @{ name = "test_m1_sqlite";    src = "scripts\test_m1_sqlite.c";    link = @("src\np_sqlite.c","src\np_probe.c"); runIn = "repo" },
    @{ name = "test_f2_ooxml";     src = "scripts\test_f2_ooxml.c";     link = @("src\np_ooxml.c","vendor\CUI\src\cui_inflate.c"); include = @("vendor\CUI\include"); runIn = "repo" },
    @{ name = "test_f9_golden";    src = "scripts\test_f9_golden.c";    link = @("src\np_ooxml.c","src\np_sqlite.c","src\np_probe.c","vendor\CUI\src\cui_inflate.c"); include = @("vendor\CUI\include"); runIn = "repo" },
    @{ name = "test_h3h4_byteintel"; src = "scripts\test_h3h4_byteintel.c"; link = @("src\np_byteintel.c") },
    @{ name = "test_h7_bytediff";   src = "scripts\test_h7_bytediff.c";   link = @("src\np_bytediff.c","src\np_integrity.c") },
    @{ name = "test_x9_searchprofile"; src = "scripts\test_x9_searchprofile.c"; link = @("src\np_searchprofile.c"); runIn = "repo" },
    @{ name = "test_x6_mcp"; src = "scripts\test_x6_mcp.c"; link = @("src\np_mcp.c", "src\np_json.c"); runIn = "repo" },
    @{ name = "test_mcp_runtime"; src = "scripts\test_mcp_runtime.c"; link = @("src\np_mcp_runtime.c","src\np_mcp.c","src\np_capability.c","src\np_agent_loop.c","src\np_openai.c","src\np_json.c"); runIn = "repo" },
    @{ name = "test_x10_kbidx"; src = "scripts\test_x10_kbidx.c"; link = @("src\np_kbidx.c", "src\np_searchprofile.c", "src\np_integrity.c"); runIn = "repo" },
    @{ name = "test_x11_searchhit"; src = "scripts\test_x11_searchhit.c"; link = @("src\np_searchhit.c", "src\np_searchprofile.c", "src\np_integrity.c"); runIn = "repo" },
    @{ name = "test_hexundo"; src = "scripts\test_hexundo.c"; link = @("src\np_hexundo.c", "src\np_bytepatch.c"); runIn = "repo" },
    @{ name = "test_ai"; src = "scripts\test_ai.c"; link = @("src\np_ai.c"); runIn = "repo" },
    @{ name = "test_r2_disasm"; src = "scripts\test_r2_disasm.c"; link = @("src\np_disasm.c"); runIn = "repo" },
    @{ name = "test_t10_sandbox"; src = "scripts\test_t10_sandbox.c"; link = @("src\np_sandbox.c"); runIn = "repo" },
    @{ name = "test_dc9_golden"; src = "scripts\test_dc9_golden.c"; link = @("src\np_deq.c", "src\np_integrity.c"); runIn = "repo" },
    @{ name = "test_f4_featcard"; src = "scripts\test_f4_featcard.c"; link = @("src\np_featcard.c","src\np_ooxml.c","src\np_sqlite.c","vendor\CUI\src\cui_inflate.c"); include = @("vendor\CUI\include"); runIn = "repo" },
    @{ name = "test_f6_sqlquery"; src = "scripts\test_f6_sqlquery.c"; link = @("src\np_sqlquery.c","src\np_sqlite.c"); runIn = "repo" },
    @{ name = "test_r3_cfg"; src = "scripts\test_r3_cfg.c"; link = @("src\np_cfg.c","src\np_disasm.c","src\np_probe.c"); runIn = "repo" },
    @{ name = "test_r5_revasst"; src = "scripts\test_r5_revasst.c"; link = @("src\np_revasst.c","src\np_cfg.c","src\np_disasm.c","src\np_probe.c"); runIn = "repo" },
    @{ name = "test_r6_patchimpact"; src = "scripts\test_r6_patchimpact.c"; link = @("src\np_patchimpact.c","src\np_cfg.c","src\np_disasm.c","src\np_probe.c","src\np_integrity.c","src\np_bytediff.c"); runIn = "repo" },
    @{ name = "test_r4_binsummary"; src = "scripts\test_r4_binsummary.c"; link = @("src\np_binsummary.c","src\np_probe.c"); runIn = "repo" },
    @{ name = "test_dc1_decomp"; src = "scripts\test_dc1_decomp.c"; link = @("src\np_decomp.c","src\np_cfg.c","src\np_disasm.c","src\np_probe.c"); runIn = "repo" },
    @{ name = "test_dc2_sourcegen"; src = "scripts\test_dc2_sourcegen.c"; link = @("src\np_dc2.c","src\np_decomp.c","src\np_cfg.c","src\np_disasm.c","src\np_probe.c"); runIn = "repo" },
    @{ name = "test_dc3_typeinfer"; src = "scripts\test_dc3_typeinfer.c"; link = @("src\np_dc3.c","src\np_decomp.c","src\np_cfg.c","src\np_disasm.c","src\np_probe.c"); runIn = "repo" },
    @{ name = "test_dc4_structrestore"; src = "scripts\test_dc4_structrestore.c"; link = @("src\np_dc4.c","src\np_cfg.c","src\np_disasm.c","src\np_probe.c"); runIn = "repo" },
    @{ name = "test_dc5_verify"; src = "scripts\test_dc5_verify.c"; link = @("src\np_dc5.c","src\np_deq.c","src\np_integrity.c","src\np_dc2.c","src\np_decomp.c","src\np_cfg.c","src\np_disasm.c","src\np_probe.c"); runIn = "repo" },
    @{ name = "test_dc8_review"; src = "scripts\test_dc8_review.c"; link = @("src\np_dc8.c","src\np_dc2.c","src\np_decomp.c","src\np_cfg.c","src\np_disasm.c","src\np_probe.c"); runIn = "repo" },
    @{ name = "test_r8_golden"; src = "scripts\test_r8_golden.c"; link = @("src\np_disasm.c", "src\np_probe.c"); runIn = "repo" },
    @{ name = "test_m2_review";    src = "scripts\test_m2_review.c";    link = @("src\np_review.c","src\np_patch.c","src\np_bytepatch.c","src\np_filesafety.c","src\np_integrity.c","src\np_job.c") },
    @{ name = "test_m4_plancard";  src = "scripts\test_m4_plancard.c";  link = @("src\np_plancard.c","src\np_texttools.c","src\np_capability.c","src\np_patch.c","src\np_job.c","src\np_probe.c","src\np_sqlite.c","src\np_toolinstall.c","src\np_toolchain.c","src\np_integrity.c","src\np_citation.c"); runIn = "repo" },
    @{ name = "test_m3_composer";  src = "scripts\test_m3_composer.c";  link = @("src\np_composer.c","src\np_review.c","src\np_patch.c","src\np_bytepatch.c","src\np_filesafety.c","src\np_integrity.c","src\np_job.c","src\np_capability.c","src\np_texttools.c","src\np_context.c","src\np_aiignore.c","src\np_citation.c"); runIn = "repo" },
    @{ name = "test_bt_builtins"; src = "scripts\test_bt_builtins.c"; link = @("src\np_bt.c", "src\np_bt_templates.c"); runIn = "repo" },
    @{ name = "test_h6_btgen"; src = "scripts\test_h6_btgen.c"; link = @("src\np_btgen.c", "src\np_bt.c"); runIn = "repo" },
    @{ name = "test_h5_texthex"; src = "scripts\test_h5_texthex.c"; link = @("src\np_texthex.c"); runIn = "repo" },
    @{ name = "test_dc6_module"; src = "scripts\test_dc6_module.c"; link = @("src\np_dc6.c"); runIn = "repo" },
    @{ name = "test_dc7_symbols"; src = "scripts\test_dc7_symbols.c"; link = @("src\np_dc7.c"); runIn = "repo" },
    @{ name = "test_r7_ext"; src = "scripts\test_r7_ext.c"; link = @("src\np_r7ext.c", "src\np_decomp.c"); runIn = "repo" },
    @{ name = "test_aitool"; src = "scripts\test_aitool.c"; link = @("src\np_aitool.c", "src\np_toolchain.c"); runIn = "repo" },
    @{ name = "test_b4diag"; src = "scripts\test_b4diag.c"; link = @("src\np_b4diag.c"); runIn = "repo" },
    @{ name = "test_agent"; src = "scripts\test_agent.c"; link = @("src\np_agent.c"); runIn = "repo" },
    @{ name = "test_t8audit"; src = "scripts\test_t8audit.c"; link = @("src\np_t8audit.c"); runIn = "repo" },
    @{ name = "test_b6inline"; src = "scripts\test_b6inline.c"; link = @("src\np_b6.c"); runIn = "repo" },
    @{ name = "test_c1doc"; src = "scripts\test_c1doc.c"; link = @("src\np_c1doc.c"); runIn = "repo" },
    @{ name = "test_c3act"; src = "scripts\test_c3act.c"; link = @("src\np_c3act.c"); runIn = "repo" },
    @{ name = "test_t9gate"; src = "scripts\test_t9gate.c"; link = @("src\np_t9gate.c","src\np_disasm.c","src\np_probe.c","src\np_ooxml.c","src\np_sqlite.c","src\np_deq.c","src\np_integrity.c","vendor\CUI\src\cui_inflate.c"); include = @("vendor\CUI\include"); runIn = "repo" },
    @{ name = "test_c4timeline"; src = "scripts\test_c4timeline.c"; link = @("src\np_c4timeline.c","src\np_integrity.c"); runIn = "repo" },
    @{ name = "test_rag"; src = "scripts\test_rag.c"; link = @("src\np_rag.c"); runIn = "repo" },
    @{ name = "test_collab"; src = "scripts\test_collab.c"; link = @("src\np_collab.c","src\np_integrity.c"); runIn = "repo" },
    @{ name = "test_multimodal"; src = "scripts\test_multimodal.c"; link = @("src\np_multimodal.c","src\np_integrity.c"); runIn = "repo" },
    @{ name = "test_layout"; src = "scripts\test_layout.c"; link = @("src\np_layout.c"); runIn = "repo" },
    @{ name = "test_skillsearch"; src = "scripts\test_skillsearch.c"; link = @("src\np_skillsearch.c","src\np_searchprofile.c","src\np_skillmgr.c","src\np_texttools.c","src\np_capability.c","src\np_patch.c","src\np_job.c","src\np_integrity.c"); runIn = "repo" },
    @{ name = "test_batch10"; src = "scripts\test_batch10.c"; link = @("src\np_preview.c","src\np_synctex.c","src\np_templates_online.c","src\np_tinytex.c","src\np_updater.c","src\np_integrity.c"); runIn = "repo" },
    @{ name = "test_f5path"; src = "scripts\test_f5path.c"; link = @("src\np_f5path.c","src\np_citation.c","src\np_integrity.c"); runIn = "repo" },
    @{ name = "test_f5ooxml"; src = "scripts\test_f5ooxml.c"; link = @("src\np_f5ooxml.c","src\np_ooxml.c","src\np_f5path.c","src\np_citation.c","src\np_integrity.c","vendor\CUI\src\cui_inflate.c"); include = @("vendor\CUI\include"); runIn = "repo" },
    @{ name = "test_docconv"; src = "scripts\test_docconv.c"; link = @("src\np_docconv.c"); runIn = "repo" },
    @{ name = "test_dcvprobe"; src = "scripts\test_dcvprobe.c"; link = @("src\np_dcvprobe.c","src\np_docconv.c"); runIn = "repo" },
    @{ name = "test_mmv"; src = "scripts\test_mmv.c"; link = @("src\np_mmv.c","src\np_mmv_backend.c","src\np_multimodal.c","src\np_integrity.c"); runIn = "repo" },
    @{ name = "test_x3api"; src = "scripts\test_x3api.c"; link = @("src\np_x3api.c","src\np_skillsearch.c","src\np_searchprofile.c","src\np_skillmgr.c","src\np_texttools.c","src\np_capability.c","src\np_patch.c","src\np_job.c","src\np_integrity.c"); runIn = "repo" },
    @{ name = "test_x3check"; src = "scripts\test_x3check.c"; link = @("src\np_x3check.c","src\np_skillsearch.c","src\np_searchprofile.c","src\np_skillmgr.c","src\np_texttools.c","src\np_capability.c","src\np_patch.c","src\np_job.c","src\np_integrity.c"); runIn = "repo" }
)

foreach ($t in $tests) {
    Write-Host "== $($t.name) ==" -ForegroundColor Cyan
    # Pass extra include dirs through the INCLUDE env var: PS 5.1 mangles
    # quoting when an array of space-containing paths is expanded inline.
    if ($t.include) {
        $env:INCLUDE = "$env:INCLUDE;" + (($t.include | ForEach-Object { Join-Path $repo $_ }) -join ';')
    }
    $srcs = @((Join-Path $repo $t.src)) + ($t.link | ForEach-Object { Join-Path $repo $_ })
    $hhFlags = @()
    if ($useHH) { $hhFlags = @("/MDd", "/FI", (Join-Path $out "heapguard.h")) }
    # vendor/rapidocrlite/include: np_ocr binds the C ABI via LoadLibrary but
    # still includes the header for struct layout and constants.
    $libs = if ($t.libs) { $t.libs } else { @() }
    cl /nologo /utf-8 /W4 @hhFlags /I (Join-Path $repo "src") `
        /I (Join-Path $repo "vendor\rapidocrlite\include") /I $out `
        /Fe:"$($t.name).exe" @srcs @libs |
        Select-String -Pattern "error|warning"
    if ($LASTEXITCODE -ne 0) { Write-Host "BUILD FAILED" -ForegroundColor Red; $fail++; continue }
    $exe = ".\$($t.name).exe"
    if ($t.runIn -eq "repo") { Push-Location $repo; $exe = Join-Path $out ($t.name + ".exe") }
    if ($usePH) { Write-Host "[pageheap] on" -ForegroundColor DarkGray; Enable-PH "$($t.name).exe" }
    try {
        & $exe
        if ($LASTEXITCODE -ne 0) {
            # Include the suite name: on CI the log tail can be the only
            # diagnosable output, and a bare "TEST FAILED" gives no clue.
            Write-Host "TEST FAILED: $($t.name)" -ForegroundColor Red
            $fail++
        }
        else { Write-Host "PASSED" -ForegroundColor Green }
    } finally {
        Disable-PH "$($t.name).exe"
    }
    if ($t.runIn -eq "repo") { Pop-Location }
}

Pop-Location
if ($fail -gt 0) { Write-Host "`n$fail test(s) failed" -ForegroundColor Red; exit 1 }
Write-Host "`nALL TESTS PASSED" -ForegroundColor Green
