@echo off
rem CI helper: build the x64-only, arm64-only and universal NSIS installers
rem from already-built payloads. All output goes to dist\.
rem
rem   make_installers.bat <version> <x64-exe> <arm64-exe>
rem
rem Either payload may be "-" if it is unavailable; at least one is required.
setlocal
cd /d "%~dp0\..\.."

set "VER=%~1"
set "X64=%~2"
set "ARM64=%~3"
if "%VER%"=="" set "VER=1.0.0"

where makensis >nul 2>nul
if errorlevel 1 (
  echo ERROR: makensis not found in PATH.
  exit /b 1
)
if not exist "dist" mkdir "dist"

set "HAVE_X64=0"
set "HAVE_ARM64=0"
if not "%X64%"=="" if not "%X64%"=="-" if exist "%X64%" set "HAVE_X64=1"
if not "%ARM64%"=="" if not "%ARM64%"=="-" if exist "%ARM64%" set "HAVE_ARM64=1"
if "%HAVE_X64%%HAVE_ARM64%"=="00" (
  echo ERROR: no payload found. Expected two paths to RapidEditor.exe.
  exit /b 1
)

rem WebView2Loader.dll is copied next to each payload by CMake POST_BUILD.
rem Pass it to NSIS so the embedded Web preview works after installation.
set "WV2_X64=-"
set "WV2_ARM64=-"
if "%HAVE_X64%"=="1" (
  set "WV2_X64=%~dp2WebView2Loader.dll"
  if not exist "%WV2_X64%" set "WV2_X64=-"
)
if "%HAVE_ARM64%"=="1" (
  set "WV2_ARM64=%~dp3WebView2Loader.dll"
  if not exist "%WV2_ARM64%" set "WV2_ARM64=-"
)

set "NSIS_WV2="
if not "%WV2_X64%"=="-" set "NSIS_WV2=%NSIS_WV2% -DWV2_X64=%WV2_X64%"
if not "%WV2_ARM64%"=="-" set "NSIS_WV2=%NSIS_WV2% -DWV2_ARM64=%WV2_ARM64%"

rem D1 local-OCR runtime (optional): bundle rapidocrlite.dll + PP-OCRv6 models
rem when present in the repo tree. All four args are passed together or none.
set "NSIS_OCR="
if exist "vendor\rapidocrlite\x64\rapidocrlite.dll" if exist "models\ocr\PP-OCRv6_det_small.onnx" if exist "models\ocr\PP-OCRv6_rec_small.onnx" if exist "models\ocr\PP-OCRv6_dict.txt" (
  set "NSIS_OCR=-DOCR_DLL=%CD%\vendor\rapidocrlite\x64\rapidocrlite.dll -DOCR_DET=%CD%\models\ocr\PP-OCRv6_det_small.onnx -DOCR_REC=%CD%\models\ocr\PP-OCRv6_rec_small.onnx -DOCR_DICT=%CD%\models\ocr\PP-OCRv6_dict.txt"
)

if "%HAVE_X64%"=="1" (
  echo Building x64 installer...
  makensis "-DPRODUCT_VERSION=%VER%" "-DOUTFILE=%CD%\dist\RapidEditor-%VER%-windows-x64-setup.exe" "-DPAYLOAD_X64=%X64%" %NSIS_WV2% %NSIS_OCR% packaging\windows\installer.nsi
  if errorlevel 1 exit /b 1
)
if "%HAVE_ARM64%"=="1" (
  echo Building arm64 installer...
  makensis "-DPRODUCT_VERSION=%VER%" "-DOUTFILE=%CD%\dist\RapidEditor-%VER%-windows-arm64-setup.exe" "-DPAYLOAD_ARM64=%ARM64%" %NSIS_WV2% %NSIS_OCR% packaging\windows\installer.nsi
  if errorlevel 1 exit /b 1
)
if "%HAVE_X64%%HAVE_ARM64%"=="11" (
  echo Building universal installer...
  makensis "-DPRODUCT_VERSION=%VER%" "-DOUTFILE=%CD%\dist\RapidEditor-%VER%-windows-universal-setup.exe" "-DPAYLOAD_X64=%X64%" "-DPAYLOAD_ARM64=%ARM64%" %NSIS_WV2% %NSIS_OCR% packaging\windows\installer.nsi
  if errorlevel 1 exit /b 1
)

echo Done. Contents of dist:
dir /b dist\*.exe
exit /b 0
