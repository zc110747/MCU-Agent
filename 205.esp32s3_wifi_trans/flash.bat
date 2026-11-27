@echo off
REM ============================================================
REM  Flash the firmware through the CH343P port (USB1).
REM
REM      flash.bat            auto-detect the CH343P COM port
REM      flash.bat COM21      use an explicit port
REM
REM  The CH343P DTR/RTS lines drive the auto-reset transistors,
REM  so esptool resets the chip itself - no button press needed.
REM  Do NOT use the native-USB port here: it is the console.
REM ============================================================
setlocal EnableExtensions
cd /d "%~dp0"

echo === flash: esp32s3_wifi_trans ===
echo.
call "%~dp0tools\run_task.bat" flash %~1
set "RC=%ERRORLEVEL%"

echo.
if "%RC%"=="0" (
    echo FLASH OK
) else (
    echo FLASH FAILED - exit code %RC%, see build_log.txt
)
echo.

if not "%BAT_NOPAUSE%"=="1" pause
endlocal & exit /b %RC%
