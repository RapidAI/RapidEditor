# One-command quality gate: build the app, run the full unit regression,
# then run the process-level E2E harnesses. Exits non-zero on any failure.
#
# Usage: powershell -ExecutionPolicy Bypass -File scripts\quality_gate.ps1 [-HardHeap]
#
# -HardHeap is forwarded to both runners (debug CRT + whole-heap check on
# every alloc/free - see run_tests.ps1 for rationale and the DELAY_FREE trap).
#
# The static-analysis layer (/analyze) is run manually on demand because it
# produces triaged warnings that are documented in reports, not gateable.

param([switch]$HardHeap)

$ErrorActionPreference = "Stop"
$repo = Split-Path -Parent (Split-Path -Parent $PSCommandPath)
$hh = @(); if ($HardHeap) { $hh = @("-HardHeap") }
$fail = 0

# ---- 1. main app build (ninja /W4) --------------------------------------
Write-Host "== [1/3] build main app ==" -ForegroundColor Cyan
$buildDir = Join-Path $repo "build-msvc"
if (Test-Path (Join-Path $buildDir "build.ninja")) {
    # ninja invokes cl.exe directly; give it the MSVC env the same way
    # run_e2e.ps1 discovers the toolset (latest edition/toolset + SDK).
    $vsRoot = "C:\Program Files\Microsoft Visual Studio"
    $vsDir = $null
    foreach ($ed in Get-ChildItem $vsRoot -Directory -ErrorAction SilentlyContinue) {
        foreach ($c in Get-ChildItem $ed.FullName -Directory -ErrorAction SilentlyContinue) {
            $msvcRoot = "$($c.FullName)\VC\Tools\MSVC"
            if (Test-Path $msvcRoot) {
                $latest = Get-ChildItem $msvcRoot -Directory | Sort-Object Name | Select-Object -Last 1
                if ($latest) { $vsDir = $latest.FullName }
            }
        }
    }
    if (-not $vsDir) { Write-Error "MSVC toolset not found under $vsRoot" }
    $sdk = "C:\Program Files (x86)\Windows Kits\10"
    $sdkVer = Get-ChildItem "$sdk\Include" -Directory | Where-Object { $_.Name -like "10.*" } |
              Sort-Object Name | Select-Object -Last 1
    $ver = $sdkVer.Name
    $env:INCLUDE = "$vsDir\include;$sdk\Include\$ver\ucrt;$sdk\Include\$ver\shared;$sdk\Include\$ver\um"
    $env:LIB = "$vsDir\lib\x64;$sdk\Lib\$ver\ucrt\x64;$sdk\Lib\$ver\um\x64"
    $env:PATH = "$vsDir\bin\Hostx64\x64;$env:PATH"
    Push-Location $buildDir
    ninja 2>&1 | Select-Object -Last 3
    if ($LASTEXITCODE -ne 0) { Write-Host "BUILD FAILED" -ForegroundColor Red; $fail++ }
    else { Write-Host "BUILD OK" -ForegroundColor Green }
    Pop-Location
} else {
    Write-Warning "no build-msvc/build.ninja - run cmake configure first; skipping app build"
}

# ---- 2. unit regression (129 suites) --------------------------------------
Write-Host "== [2/3] unit regression ==" -ForegroundColor Cyan
$log = Join-Path $env:TEMP "rapideditor-gate-tests.log"
powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $repo "scripts\run_tests.ps1") @hh *> $log
Get-Content $log | Select-Object -Last 2
if ($LASTEXITCODE -ne 0 -or (Get-Content $log | Select-String -Pattern "TEST FAILED" -Quiet)) {
    Write-Host "REGRESSION FAILED" -ForegroundColor Red; $fail++
} else {
    Write-Host "REGRESSION OK" -ForegroundColor Green
}

# ---- 3. process-level E2E -------------------------------------------------
Write-Host "== [3/3] process-level E2E ==" -ForegroundColor Cyan
$elog = Join-Path $env:TEMP "rapideditor-gate-e2e.log"
powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $repo "scripts\run_e2e.ps1") @hh *> $elog
Get-Content $elog | Select-Object -Last 2
if ($LASTEXITCODE -ne 0 -or (Get-Content $elog | Select-String -Pattern "FAILED" -Quiet)) {
    Write-Host "E2E FAILED" -ForegroundColor Red; $fail++
} else {
    Write-Host "E2E OK" -ForegroundColor Green
}

if ($fail -gt 0) { Write-Host "`nQUALITY GATE: $fail stage(s) failed" -ForegroundColor Red; exit 1 }
Write-Host "`nQUALITY GATE: ALL GREEN" -ForegroundColor Green
