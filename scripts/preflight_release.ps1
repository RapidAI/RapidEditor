# Release preflight: export a chosen commit to a temp tree and run the same
# build + regression + E2E gates there. This is deliberately NOT the worktree:
# v1.3.13 shipped three broken tags because declarations existed only as
# uncommitted changes and incremental local builds could not see the gap.
#
# Usage:
#   powershell -ExecutionPolicy Bypass -File scripts\preflight_release.ps1
#   powershell -ExecutionPolicy Bypass -File scripts\preflight_release.ps1 -Ref v1.3.13 -Quick
#
# -Ref     Git ref to export (default HEAD, i.e. what a new tag would point at)
# -Quick   Skip process-level E2E (useful when offline or without pandoc)

param(
    [string]$Ref = 'HEAD',
    [switch]$Quick
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent (Split-Path -Parent $PSCommandPath)
$gitExe = 'C:\Program Files\Git\cmd\git.exe'
if (-not (Test-Path $gitExe)) { $gitExe = (Get-Command git -ErrorAction Stop).Source }

$tmp = Join-Path $env:TEMP ('rapideditor-preflight-' + [guid]::NewGuid().ToString('N').Substring(0, 10))
$fail = 0
New-Item -ItemType Directory -Force -Path $tmp | Out-Null

try {
    Write-Host "== [1/6] clean export: $Ref ==" -ForegroundColor Cyan
    $tar = Join-Path $tmp 'tree.tar'
    & $gitExe -C $repo archive --format=tar $Ref -o $tar
    if ($LASTEXITCODE -ne 0) { throw "git archive failed for $Ref" }
    tar -xf $tar -C $tmp
    if ($LASTEXITCODE -ne 0) { throw 'tar extract failed' }
    Remove-Item -Force $tar

    # Cross-platform code guarded by #if must have balanced #if/#elif/#else.
    # A malformed chain (e.g. #else after #else) compiles fine on Windows but
    # breaks macOS/Linux/Android; catch it before pushing a tag.
    Write-Host "== [2/6] preprocessor structure ==" -ForegroundColor Cyan
    $ppBad = $false
    $srcDir = Join-Path $tmp 'src'
    foreach ($f in Get-ChildItem -Recurse -File -Path $srcDir -Filter '*.c') {
        $stack = New-Object System.Collections.Stack
        foreach ($line in [System.IO.File]::ReadLines($f.FullName)) {
            $t = $line.Trim()
            if ($t -match '^#\s*(if|ifdef|ifndef)\b') { $stack.Push($false) | Out-Null }
            elseif ($t -match '^#\s*elif\b') {
                if ($stack.Count -eq 0 -or $stack.Peek()) { $ppBad = $true }
            } elseif ($t -match '^#\s*else\b') {
                if ($stack.Count -eq 0 -or $stack.Peek()) { $ppBad = $true }
                $stack.Pop() | Out-Null; $stack.Push($true) | Out-Null
            } elseif ($t -match '^#\s*endif\b') {
                if ($stack.Count -eq 0) { $ppBad = $true } else { $stack.Pop() | Out-Null }
            }
        }
        if ($stack.Count -ne 0) { $ppBad = $true }
    }
    if ($ppBad) { Write-Host 'PREPROCESSOR STRUCTURE FAILED' -ForegroundColor Red; $fail++ }
    else { Write-Host 'PREPROCESSOR STRUCTURE OK' -ForegroundColor Green }

    # Packaging scripts on all three platforms silently skip OCR when a shared
    # library or model is absent (the `if [ -f ... ]` guards). CI stays green
    # but users get an installer with no local OCR. Assert every platform's
    # payload is present in the clean export so a missing binary blocks the tag.
    Write-Host "== [3/6] OCR payload completeness ==" -ForegroundColor Cyan
    $ocrPayload = @(
        'vendor\rapidocrlite\x64\rapidocrlite.dll',
        'vendor\rapidocrlite\linux_x86_64\librapidocrlite.so.5.0.0',
        'vendor\rapidocrlite\linux_aarch64\librapidocrlite.so.5.0.0',
        'vendor\rapidocrlite\macos_x86_64\librapidocrlite.5.0.0.dylib',
        'vendor\rapidocrlite\macos_arm64\librapidocrlite.5.0.0.dylib',
        'models\ocr\PP-OCRv6_det_small.onnx',
        'models\ocr\PP-OCRv6_rec_small.onnx',
        'models\ocr\PP-OCRv6_dict.txt'
    )
    $missing = @($ocrPayload | Where-Object { -not (Test-Path (Join-Path $tmp $_)) })
    if ($missing.Count -gt 0) {
        $missing | ForEach-Object { Write-Host "  MISSING: $_" -ForegroundColor Red }
        Write-Host 'OCR PAYLOAD INCOMPLETE - installers would ship without OCR' -ForegroundColor Red
        $fail++
    } else {
        Write-Host 'OCR PAYLOAD OK (5 runtimes + 3 model files)' -ForegroundColor Green
    }

    Write-Host "== [4/6] configure + build (MSVC /W4) ==" -ForegroundColor Cyan
    $vsRoot = 'C:\Program Files\Microsoft Visual Studio'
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
    if (-not $vsDir) { throw "MSVC toolset not found under $vsRoot" }
    $sdk = 'C:\Program Files (x86)\Windows Kits\10'
    $sdkVer = Get-ChildItem "$sdk\Include" -Directory | Where-Object { $_.Name -like '10.*' } |
              Sort-Object Name | Select-Object -Last 1
    if (-not $sdkVer) { throw "Windows SDK not found under $sdk" }
    $ver = $sdkVer.Name
    $env:INCLUDE = "$vsDir\include;$sdk\Include\$ver\ucrt;$sdk\Include\$ver\shared;$sdk\Include\$ver\um;$sdk\Include\$ver\winrt"
    $env:LIB = "$vsDir\lib\x64;$sdk\Lib\$ver\ucrt\x64;$sdk\Lib\$ver\um\x64"
    $env:PATH = "$vsDir\bin\Hostx64\x64;$sdk\bin\$ver\x64;$env:PATH"
    $blog = Join-Path $env:TEMP 'rapideditor-preflight-build.log'
    & cmake -S $tmp -B (Join-Path $tmp 'build-msvc') -G Ninja -DCMAKE_BUILD_TYPE=Release *> $blog
    if ($LASTEXITCODE -eq 0) {
        & cmake --build (Join-Path $tmp 'build-msvc') --parallel *>> $blog
    }
    if ($LASTEXITCODE -ne 0) {
        Get-Content $blog | Select-Object -Last 30
        Write-Host "BUILD FAILED - clean tree at $Ref does not compile" -ForegroundColor Red
        $fail++
    } else {
        Write-Host 'BUILD OK' -ForegroundColor Green
    }

    if ($fail -eq 0) {
        Write-Host "== [5/6] unit regression ==" -ForegroundColor Cyan
        $tlog = Join-Path $env:TEMP 'rapideditor-preflight-tests.log'
        & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $tmp 'scripts\run_tests.ps1') *> $tlog
        Get-Content $tlog | Select-Object -Last 3
        if ($LASTEXITCODE -ne 0 -or (Get-Content $tlog | Select-String -Pattern 'TEST FAILED' -Quiet)) {
            Write-Host 'REGRESSION FAILED' -ForegroundColor Red
            $fail++
        } else {
            Write-Host 'REGRESSION OK' -ForegroundColor Green
        }
    }

    if ($fail -eq 0 -and -not $Quick) {
        Write-Host "== [6/6] process-level E2E ==" -ForegroundColor Cyan
        $elog = Join-Path $env:TEMP 'rapideditor-preflight-e2e.log'
        & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $tmp 'scripts\run_e2e.ps1') *> $elog
        Get-Content $elog | Select-Object -Last 3
        if ($LASTEXITCODE -ne 0 -or (Get-Content $elog | Select-String -Pattern 'FAILED' -Quiet)) {
            Write-Host 'E2E FAILED' -ForegroundColor Red
            $fail++
        } else {
            Write-Host 'E2E OK' -ForegroundColor Green
        }
    } elseif ($Quick) {
        Write-Host '== [6/6] E2E skipped (-Quick) ==' -ForegroundColor Yellow
    }

    if ($fail -gt 0) {
        Write-Host "`nPREFLIGHT FAILED: $fail stage(s) - DO NOT PUSH THE TAG" -ForegroundColor Red
        exit 1
    }
    Write-Host "`nPREFLIGHT GREEN: $Ref is safe to tag" -ForegroundColor Green
} finally {
    Remove-Item -Recurse -Force $tmp -ErrorAction SilentlyContinue
}
