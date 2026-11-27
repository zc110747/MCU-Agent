@echo off
REM ============================================================
REM  One-click build for the ESP32-S3 serial/SPI-to-WiFi module.
REM  Named build_oneclick.bat so the repository-wide build_all.bat
REM  picks it up (it looks for exactly this name).
REM
REM      build_oneclick.bat            incremental build
REM      build_oneclick.bat clean      full rebuild
REM
REM  Full idf.py output is mirrored into build_log.txt.
REM  Automated runs may set BAT_NOPAUSE=1 to skip the pause;
REM  build_all.bat instead feeds stdin from nul, which does the same.
REM ============================================================
setlocal EnableExtensions
cd /d "%~dp0"

set "TASK=build"
if /i "%~1"=="clean" set "TASK=clean"

echo === build: esp32s3_wifi_trans ===
echo.
call "%~dp0tools\run_task.bat" %TASK%
set "RC=%ERRORLEVEL%"

echo.
if "%RC%"=="0" (
    echo BUILD OK - firmware: build\esp32s3_wifi_trans.bin
) else (
    echo BUILD FAILED - exit code %RC%, see build_log.txt
)
echo.

if not "%BAT_NOPAUSE%"=="1" pause
endlocal & exit /b %RC%
