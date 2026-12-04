# One-shot E2E runner for RapidEditor's process-level harnesses.
# Usage: powershell -ExecutionPolicy Bypass -File scripts\run_e2e.ps1 [-HardHeap] [-OnlyOcr]
#
# -OnlyOcr: build/run only e2e_ocr (no mock server, no pandoc needed). Used
#           in CI's Windows job, where the OCR harness is the only one whose
#           runtime dependencies (vendored dll + models) are all in-repo.
#
# - e2e_x3:  np_x3_api_search -> np_net_get_json (WinHTTP) -> scripts\mock_x3.py
#            (nine scenarios; the scrub-key case reads env X3_E2E_KEY).
# - e2e_dcv: np_dcv plan -> real pandoc spawn -> render (skips when pandoc
#            is not installed; set PANDOC_EXE to point at a specific exe).
# - e2e_ocr: D1 local OCR -> real RapidOCRLite platform library + bundled
#            PP-OCRv6 models (skips when vendor/rapidocrlite is absent).
#
# -HardHeap: build the harnesses with the debug CRT + the same forced-include
# heap guard run_tests.ps1 uses (whole-heap check on every alloc/free).
#
# Both harnesses run in a temp working dir so repo stays clean; the mock
# server is started/stopped here, by port.

param([switch]$HardHeap, [switch]$OnlyOcr)

$ErrorActionPreference = "Stop"
$repo = Split-Path -Parent (Split-Path -Parent $PSCommandPath)
$gflags = "C:\Program Files (x86)\Windows Kits\10\Debuggers\x64\gflags.exe"
$usePH = $false   # PageHeap needs admin; HardHeap is the no-elevation default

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

$env:INCLUDE = "$vsDir\include;$sdk\Include\$ver\ucrt;$sdk\Include\$ver\shared;$sdk\Include\$ver\um;$repo\src;$repo\vendor\rapidocrlite\include"
$env:LIB = "$vsDir\lib\x64;$sdk\Lib\$ver\ucrt\x64;$sdk\Lib\$ver\um\x64"
$env:PATH = "$vsDir\bin\Hostx64\x64;$env:PATH"

$out = Join-Path $env:TEMP "rapideditor-e2e"
New-Item -ItemType Directory -Force $out | Out-Null

# HardHeap guard header (same content/rationale as run_tests.ps1).
$hhFlags = @()
if ($HardHeap -and -not $usePH) {
    [System.IO.File]::WriteAllText((Join-Path $out "heapguard.h"), @'
#if defined(_DEBUG)
#include <crtdbg.h>
static int heapguard_init(void) {
    /* CHECK_ALWAYS_DF validates the whole heap on every alloc/free.
       Do NOT add _CRTDBG_DELAY_FREE_MEM_DF - see run_tests.ps1. */
    _CrtSetDbgFlag(_CRTDBG_ALLOC_MEM_DF | _CRTDBG_CHECK_ALWAYS_DF);
    return 0;
}
#pragma section(".CRT$XCU", read)
__declspec(allocate(".CRT$XCU")) static int (*heapguard_p)(void) = heapguard_init;
#endif
'@, (New-Object System.Text.UTF8Encoding($false)))
    $hhFlags = @("/MDd", "/FI", (Join-Path $out "heapguard.h"))
}

$fail = 0
Set-Location $out

if (-not $OnlyOcr) {
    Write-Host "== build e2e_x3 ==" -ForegroundColor Cyan
    cl /nologo /utf-8 /W4 /D_CRT_SECURE_NO_WARNINGS @hhFlags /I "$repo\src" `
        /I "$repo\vendor\CUI\include" `
        /Fe:e2e_x3.exe `
        "$repo\scripts\e2e_x3.c" `
        "$repo\src\np_x3api.c" "$repo\src\np_net.c" "$repo\src\np_skillsearch.c" `
        "$repo\src\np_searchprofile.c" "$repo\src\np_skillmgr.c" "$repo\src\np_texttools.c" `
        "$repo\src\np_capability.c" "$repo\src\np_patch.c" "$repo\src\np_job.c" `
        "$repo\src\np_integrity.c" "$repo\src\np_zip.c" `
        "$repo\vendor\CUI\src\cui_inflate.c" user32.lib winhttp.lib |
        Select-String -Pattern "error"
    if ($LASTEXITCODE -ne 0) { Write-Host "BUILD FAILED" -ForegroundColor Red; exit 1 }

    Write-Host "== build e2e_dcv ==" -ForegroundColor Cyan
    cl /nologo /utf-8 /W4 /D_CRT_SECURE_NO_WARNINGS @hhFlags /I "$repo\src" `
        /I "$repo\vendor\rapidocrlite\include" `
        /Fe:e2e_dcv.exe `
        "$repo\scripts\e2e_dcv_pandoc.c" "$repo\src\np_docconv.c" |
        Select-String -Pattern "error|warning"
    if ($LASTEXITCODE -ne 0) { Write-Host "BUILD FAILED" -ForegroundColor Red; exit 1 }
}

Write-Host "== build e2e_ocr ==" -ForegroundColor Cyan
cl /nologo /utf-8 /W4 /D_CRT_SECURE_NO_WARNINGS @hhFlags /I "$repo\src" `
    /I "$repo\vendor\rapidocrlite\include" `
    /Fe:e2e_ocr.exe `
    "$repo\scripts\e2e_ocr.c" "$repo\src\np_ocr.c" |
    Select-String -Pattern "error|warning"
if ($LASTEXITCODE -ne 0) { Write-Host "BUILD FAILED" -ForegroundColor Red; exit 1 }

if (-not $OnlyOcr) {
    # ---- run e2e_x3 with the mock provider -----------------------------
    Write-Host "== e2e_x3 (mock on 127.0.0.1:8765) ==" -ForegroundColor Cyan
    $mock = Start-Process python -ArgumentList "`"$repo\scripts\mock_x3.py`"" `
            -WorkingDirectory $repo -PassThru -WindowStyle Hidden
    $env:X3_E2E_KEY = "sk-live-abc123"   # scrub-key case asserts this exact value
    try {
        Push-Location $out
        & ".\e2e_x3.exe"
        if ($LASTEXITCODE -ne 0) { Write-Host "E2E_X3 FAILED" -ForegroundColor Red; $fail++ }
        Pop-Location
    } finally {
        Get-Process -Id $mock.Id -ErrorAction SilentlyContinue | Stop-Process -Force -Confirm:$false
        # belt and braces: kill anything still listening on the mock port
        Get-NetTCPConnection -LocalPort 8765 -State Listen -ErrorAction SilentlyContinue |
            ForEach-Object { Stop-Process -Id $_.OwningProcess -Force -Confirm:$false }
    }

    # ---- run e2e_dcv with real pandoc ----------------------------------
    Write-Host "== e2e_dcv (real pandoc spawn) ==" -ForegroundColor Cyan
    if ($env:PANDOC_EXE) { $env:PATH = "$env:PANDOC_EXE;$env:PATH" }
    Copy-Item (Join-Path $repo "tests\golden\docconv_test.md") $out -Force
    Push-Location $out
    & ".\e2e_dcv.exe"
    if ($LASTEXITCODE -ne 0) { Write-Host "E2E_DCV FAILED" -ForegroundColor Red; $fail++ }
    Pop-Location
}

# ---- run e2e_ocr against the bundled vendor dll + models ---------------
Write-Host "== e2e_ocr (real RapidOCRLite engine + PP-OCRv6) ==" -ForegroundColor Cyan
Push-Location $repo   # harness locates vendor/ + models/ from the repo root
& "$out\e2e_ocr.exe"
if ($LASTEXITCODE -ne 0) { Write-Host "E2E_OCR FAILED" -ForegroundColor Red; $fail++ }
Pop-Location

if ($fail -gt 0) { Write-Host "`n$fail E2E harness(es) failed" -ForegroundColor Red; exit 1 }
Write-Host "`nE2E ALL PASS" -ForegroundColor Green
